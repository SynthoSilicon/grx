// The grid, and what gets in the way of a cell's tracks.

#include "chip.hpp"

using namespace grx;
using namespace grx::test;

namespace
{
    // Cells of 2 um: ten tracks on M1 to M5, five on M6 to M8.
    struct Capacity : ::testing::Test
    {
        Chip chip;
        std::function<bool(le::RouteId)> keeps;

        Capacity() { chip.die({{0, 0}, {20000, 10000}}); }

        std::vector<float> open(const std::string &layer)
        {
            const le::ReadView view = chip.session.read();
            const std::vector<RoutingLayer> layers = routing_layers(view.root(), chip.technology);
            const auto flat = ok(view.connectivity(chip.top));
            const PlacedPins pins(view, *flat, chip.layout, layers);
            const Grid grid(pins.die(view).value(), 2000);
            EXPECT_EQ(grid.columns, 10u);
            EXPECT_EQ(grid.rows, 5u);
            std::uint32_t at = 0;
            while (layers[at].name != layer)
                ++at;
            // With the layer below, to see that each reads its own.
            const LayerRange range{at == 0 ? 0 : at - 1, at};
            const std::vector<float> all = open_tracks(view, pins, chip.layout, layers, range, grid, keeps);
            EXPECT_EQ(all.size(), (range.highest - range.lowest + 1) * 50u);
            return {all.end() - 50, all.end()};
        }

        void expect(const std::string &layer, const std::map<std::pair<int, int>, float> &different, float others)
        {
            const std::vector<float> found = open(layer);
            for (int y = 0; y < 5; ++y)
                for (int x = 0; x < 10; ++x)
                {
                    const auto it = different.find({x, y});
                    EXPECT_FLOAT_EQ(found[std::size_t(y * 10 + x)], it == different.end() ? others : it->second) << layer << " at " << x << ", " << y;
                }
        }
    };
}

TEST(Grid, TheLastCellsTakeWhatIsLeft)
{
    const Grid grid({{100, 200}, {100 + 1040, 200 + 2560}}, 1000);
    EXPECT_EQ(grid.columns, 1u);
    EXPECT_EQ(grid.rows, 3u);
    EXPECT_EQ(grid.box(0, 0), (le::Rect{{100, 200}, {1140, 1200}}));
    EXPECT_EQ(grid.box(0, 2), (le::Rect{{100, 2200}, {1140, 2760}}));
    EXPECT_EQ(grid.row(1199), 0u);
    EXPECT_EQ(grid.row(1200), 1u);
    EXPECT_EQ(grid.row(0), 0u); // off the die
    EXPECT_EQ(grid.row(9999), 2u);
    EXPECT_EQ(grid.column(1139), 0u);
    const Grid small({{0, 0}, {10, 10}}, 1000);
    EXPECT_EQ(small.columns, 1u);
}

TEST(Cover, PolygonsAsRects)
{
    // An L.
    const std::vector<le::Point> l{{0, 0}, {30, 0}, {30, 10}, {10, 10}, {10, 20}, {0, 20}};
    EXPECT_EQ(detail::cover(l), (std::vector<le::Rect>{{{0, 0}, {30, 10}}, {{0, 10}, {10, 20}}}));
    const std::vector<le::Point> triangle{{0, 0}, {10, 0}, {0, 10}};
    EXPECT_EQ(detail::cover(triangle), (std::vector<le::Rect>{{{0, 0}, {10, 10}}}));
}

TEST_F(Capacity, EmptyLayersHaveAllTheirTracks)
{
    expect("M3", {}, 10.0f);
    expect("M4", {}, 10.0f);
    expect("M7", {}, 5.0f);
}

TEST_F(Capacity, TracksComeFromTheLayout)
{
    {
        le::WriteView view = chip.session.write("edit");
        ok(view.create_track({.layout = chip.layout, .is_x = false, .start = 500, .count = 10, .step = 1000, .layer_names = {"M3"}}));
        // Those along x are for wires that run up.
        ok(view.create_track({.layout = chip.layout, .is_x = true, .start = 100, .count = 7, .step = 100, .layer_names = {"M3", "M4"}}));
    }
    expect("M3", {}, 2.0f);
    expect("M4", {{{0, 0}, 7.0f}, {{0, 1}, 7.0f}, {{0, 2}, 7.0f}, {{0, 3}, 7.0f}, {{0, 4}, 7.0f}}, 0.0f);
}

TEST_F(Capacity, StrapsAlongTracksBlockThem)
{
    // With 0.1 um of space and half a wire, tracks at 4.7 and 5.3 um are just
    // far enough away, and those at 4.9 and 5.1 aren't.
    chip.strap(chip.layout, "M3", {{0, 4850}, {20000, 5150}});
    std::map<std::pair<int, int>, float> row;
    for (int x = 0; x < 10; ++x)
        row[{x, 2}] = 8.0f;
    expect("M3", row, 10.0f);
    expect("M4", {}, 10.0f);
    expect("M2", {}, 10.0f);
}

TEST_F(Capacity, WideStrapsNeedMoreSpace)
{
    chip.layer_with_table("M9", {.lengths = {0}, .widths = {0, 300}, .spacings = {100, 300}});
    chip.strap(chip.layout, "M9", {{0, 4800}, {20000, 5200}});
    std::map<std::pair<int, int>, float> row;
    for (int x = 0; x < 10; ++x)
        row[{x, 2}] = 4.0f;
    expect("M9", row, 10.0f);
}

TEST_F(Capacity, StrapsAcrossTracksLeaveTheLongestPart)
{
    // Of the cell from 4 to 6 um, 4.9 to 5.1 and 0.1 um on each side: parts 6
    // to 9 of 16.
    chip.strap(chip.layout, "M3", {{4900, 0}, {5100, 10000}});
    std::map<std::pair<int, int>, float> column;
    for (int y = 0; y < 5; ++y)
        column[{2, y}] = 10.0f * 6.0f / 16.0f;
    expect("M3", column, 10.0f);
}

TEST_F(Capacity, SpecialPathsBlockTheirWidth)
{
    {
        le::WriteView view = chip.session.write("edit");
        const le::RouteId route = ok(view.create_route({.layout = chip.layout, .name = "VSS"}));
        le::ShapeData data{.owner = le::ShapeOwner::route(route), .layer = chip.layers.at("M5"), .is_special = true};
        le::Path path;
        path.width = 300;
        path.polygon.points = {{0, 1000}, {20000, 1000}};
        data.paths = std::vector<le::Path>{path};
        ok(view.create_shape(std::move(data)));
    }
    std::map<std::pair<int, int>, float> row;
    for (int x = 0; x < 10; ++x)
        row[{x, 0}] = 8.0f;
    expect("M5", row, 10.0f);
}

TEST_F(Capacity, RegularWiringCountsOnlyWhenKept)
{
    chip.strap(chip.layout, "M3", {{0, 4850}, {20000, 5150}}, false);
    expect("M3", {}, 10.0f);
    keeps = [](le::RouteId) { return true; };
    std::map<std::pair<int, int>, float> row;
    for (int x = 0; x < 10; ++x)
        row[{x, 2}] = 8.0f;
    expect("M3", row, 10.0f);
}

TEST_F(Capacity, BlockagesBlockTheirLayerAndNoMore)
{
    // create_blockage takes no blockage without a Placement.
    chip.add("u1", chip.inv, {0, 0});
    const le::PlacementId cell = chip.placement("u1");
    {
        le::WriteView view = chip.session.write("edit");
        const le::BlockageId id = ok(view.create_blockage({.layout = chip.layout, .kind = le::BlockageKind::ROUTING, .layer_name = "M4", .placement = cell, .spacing = 0}));
        le::ShapeData data{.owner = le::ShapeOwner::blockage(id), .layer = chip.layers.at("M4")};
        data.rects = std::vector<le::Rect>{{{4000, 2000}, {8000, 6000}}};
        ok(view.create_shape(std::move(data)));
        const le::BlockageId other = ok(view.create_blockage({.layout = chip.layout, .kind = le::BlockageKind::PLACEMENT, .placement = cell}));
        le::ShapeData everywhere{.owner = le::ShapeOwner::blockage(other), .layer = {}, .purpose = le::ShapePurpose::PLACEMENT_BLOCKAGE};
        everywhere.rects = std::vector<le::Rect>{{{0, 0}, {20000, 10000}}};
        ok(view.create_shape(std::move(everywhere)));
    }
    expect("M4", {{{2, 1}, 0.0f}, {{3, 1}, 0.0f}, {{2, 2}, 0.0f}, {{3, 2}, 0.0f}}, 10.0f);
    expect("M5", {}, 10.0f);
}

TEST_F(Capacity, PlacedCellsBlockWithPinsAndObstructions)
{
    {
        le::WriteView view = chip.session.write("edit");
        const le::ObstructionId obstruction = ok(view.create_obstruction({.abstract = view.root().get_design_abstract(chip.buf)}));
        // The left half of the cell.
        le::ShapeData data{.owner = le::ShapeOwner::obstruction(obstruction), .layer = chip.layers.at("M2"), .spacing = 0};
        data.rects = std::vector<le::Rect>{{{0, 0}, {2000, 2000}}};
        ok(view.create_shape(std::move(data)));
    }
    chip.add("u1", chip.buf, {4000, 2000});
    chip.add("u2", chip.buf, {4000, 4000}, le::Orientation::FN); // the right half
    expect("M2", {{{2, 1}, 0.0f}, {{3, 2}, 0.0f}}, 10.0f);
    // Its M1 pin at (0.3, 0.7), 0.2 um square: three tracks, from 0.1 to 0.5 um.
    EXPECT_FLOAT_EQ(open("M1")[1 * 10 + 2], 7.0f + 3.0f * 12.0f / 16.0f);
}

TEST_F(Capacity, UnplacedCellsDoNotBlock)
{
    chip.add("u1", chip.inv, {4000, 2000});
    const float with = open("M1")[12];
    EXPECT_LT(with, 10.0f);
    chip.change("u1", {.placement_status = le::PlacementStatus::UNPLACED});
    EXPECT_FLOAT_EQ(open("M1")[12], 10.0f);
}
