// The congestion map: its ranges, what it saves between drawings, and what it
// puts on the design view.

#include "chip.hpp"

#include "grx/map.hpp"
#include "../../src/map_cache.hpp"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

using namespace grx;
using namespace grx::test;

namespace
{
    constexpr double kNoEnd = std::numeric_limits<double>::infinity();

    /// 3 by 2 cells, the last column half as wide again. H and H2 run across.
    std::shared_ptr<Result> small()
    {
        auto result = std::make_shared<Result>();
        Congestion &congestion = result->congestion;
        congestion.grid = Grid({{0, 0}, {3499, 2000}}, 1000);
        congestion.layers = {{"H", true}, {"V", false}, {"H2", true}};
        congestion.open = {10, 10, 10, 10, 0, 0, /**/ 20, 20, 20, 20, 0, 0, /**/ 30, 30, 30, 30, 0, 0};
        congestion.used = {5, 10, 11, 0, 0, 1, /**/ 5, 5, 5, 0, 0, 0, /**/ 3, 6, 27, 0, 0, 0};
        return result;
    }

    /// All 3 by 2 cells, a pixel for each.
    constexpr MapPart kWhole{.columns = 3, .rows = 2};

    std::vector<Range> two() { return {{0.0, 50.0, 0x0000FF}, {50.0, kNoEnd, 0xFF0000}}; }
}

TEST(Map, PercentOfTheFullestLayerThatIsntHidden)
{
    const Congestion congestion = small()->congestion;
    const float over = std::numeric_limits<float>::infinity(); // wires where nothing is open
    using Names = std::vector<std::string>;
    EXPECT_EQ(percent_used(congestion), (std::vector<float>{50, 100, 110, 0, -1, over}));
    EXPECT_EQ(percent_used(congestion, Names{"H"}), (std::vector<float>{25, 25, 90, 0, -1, -1}));
    EXPECT_EQ(percent_used(congestion, Names{"H", "V"}), (std::vector<float>{10, 20, 90, 0, -1, -1}));
    EXPECT_EQ(percent_used(congestion, Names{"H2", "M9"}), (std::vector<float>{50, 100, 110, 0, -1, over})) << "M9 is a layer of another design";
    EXPECT_EQ(percent_used(congestion, Names{"V", "H2", "H"}), std::vector<float>(6, -1.0f));
}

TEST(Map, ARangeHoldsItsEndAndNotItsStart)
{
    const Range range{80.0, 90.0, 0};
    EXPECT_FALSE(range.holds(80.0f));
    EXPECT_TRUE(range.holds(80.5f));
    EXPECT_TRUE(range.holds(90.0f));
    EXPECT_FALSE(range.holds(90.5f));
    EXPECT_TRUE((Range{0.0, 10.0, 0}.holds(0.0f)));
    EXPECT_FALSE((Range{0.0, 10.0, 0}.holds(-1.0f))) << "nothing there";
    EXPECT_TRUE((Range{100.0, kNoEnd, 0}.holds(std::numeric_limits<float>::infinity())));
    EXPECT_FALSE((Range{100.0, kNoEnd, 0}.holds(100.0f))) << "full, and not overfull";
}

TEST(Map, RefusesRangesOutOfOrder)
{
    EXPECT_TRUE(check_ranges(default_ranges()));
    EXPECT_TRUE(check_ranges({}));
    EXPECT_TRUE(check_ranges(std::vector<Range>{{0, 10, 0}, {20, 30, 0}})) << "a gap";
    EXPECT_FALSE(check_ranges(std::vector<Range>{{10, 10, 0}}));
    EXPECT_FALSE(check_ranges(std::vector<Range>{{0, 60, 0}, {50, 80, 0}}));
    EXPECT_FALSE(check_ranges(std::vector<Range>{{-1, 60, 0}}));
    EXPECT_FALSE(check_ranges(std::vector<Range>{{0, std::nan(""), 0}}));
    EXPECT_FALSE(check_ranges(std::vector<Range>{{0, kNoEnd, 0}, {50, 80, 0}}));
    std::vector<Range> many;
    for (std::size_t i = 0; i < kMostRanges; ++i)
        many.push_back({double(i), double(i + 1), 0});
    EXPECT_TRUE(check_ranges(many));
    many.push_back({double(kMostRanges), kNoEnd, 0});
    EXPECT_FALSE(check_ranges(many));
}

TEST(Map, MovingAnEndTakesTheTouchingRangeWithIt)
{
    std::vector<Range> ranges = {{60, 70, 1}, {70, 80, 2}, {85, kNoEnd, 3}};
    EXPECT_TRUE(move_end(ranges, 0, 75));
    EXPECT_EQ(ranges, (std::vector<Range>{{60, 75, 1}, {75, 80, 2}, {85, kNoEnd, 3}}));
    EXPECT_TRUE(move_start(ranges, 1, 65));
    EXPECT_EQ(ranges, (std::vector<Range>{{60, 65, 1}, {65, 80, 2}, {85, kNoEnd, 3}}));
    EXPECT_TRUE(move_end(ranges, 1, 82)) << "into the gap";
    EXPECT_EQ(ranges[2].from, 85);
    const std::vector<Range> before = ranges;
    EXPECT_FALSE(move_end(ranges, 0, 90)) << "past the next range's end";
    EXPECT_FALSE(move_start(ranges, 1, 50));
    EXPECT_FALSE(move_end(ranges, 0, std::nan("")));
    EXPECT_EQ(ranges, before);
}

TEST(Map, SplitsARange)
{
    std::vector<Range> ranges = {{60, 70, 1}, {100, kNoEnd, 2}};
    split_range(ranges, 1);
    split_range(ranges, 0);
    EXPECT_EQ(ranges, (std::vector<Range>{{60, 65, 1}, {65, 70, 1}, {100, 120, 2}, {120, kNoEnd, 2}}));
}

// Each test below reads the saved values, changes one thing they depend on, and
// reads them again.
TEST(MapCache, FollowsTheRouting)
{
    MapCache cache;
    const MapSettings settings{.ranges = two()};
    auto result = small();
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{2, 3}));
    const auto image = cache.image(result, settings, kWhole);
    auto other = small();
    std::ranges::fill(other->congestion.used, 0.0f);
    EXPECT_NE(cache.image(other, settings, kWhole)->pixels, image->pixels);
    EXPECT_EQ(cache.counts(other, settings), (std::vector<std::size_t>{4, 0}));
    EXPECT_EQ(cache.percent(other, settings), (std::vector<float>{0, 0, 0, 0, -1, -1}));
}

TEST(MapCache, FollowsTheHiddenLayers)
{
    MapCache cache;
    MapSettings settings{.ranges = two()};
    const auto result = small();
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{2, 3}));
    const auto image = cache.image(result, settings, kWhole);
    settings.hidden = {"H"};
    EXPECT_NE(cache.image(result, settings, kWhole)->pixels, image->pixels);
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{3, 1}));
    EXPECT_EQ(cache.percent(result, settings)[2], 90.0f);
    settings.hidden = {"H", "V", "H2"};
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels, std::vector<std::uint32_t>(6, 0u));
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{0, 0}));
    settings.hidden.clear();
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels, image->pixels);
}

TEST(MapCache, FollowsTheEndsOfTheRanges)
{
    MapCache cache;
    MapSettings settings{.ranges = two(), .opacity = 1.0};
    const auto result = small();
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels, (std::vector<std::uint32_t>{0xFF0000FF, 0xFFFF0000, 0xFFFF0000, 0xFF0000FF, 0, 0xFFFF0000}));
    settings.ranges[0].to = 100.0;
    settings.ranges[1].from = 100.0;
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[1], 0xFF0000FF);
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{3, 2}));
    settings.ranges[1].to = 120.0;
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[5], 0u);
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{3, 1}));
    settings.ranges.pop_back();
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[2], 0u);
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{3}));
}

TEST(MapCache, FollowsTheColorsSwitchesAndOpacity)
{
    MapCache cache;
    MapSettings settings{.ranges = two(), .opacity = 1.0};
    const auto result = small();
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[0], 0xFF0000FF);
    settings.ranges[0].color = 0x00FF00;
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[0], 0xFF00FF00);
    settings.ranges[0].on = false;
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[0], 0u);
    EXPECT_EQ(cache.counts(result, settings), (std::vector<std::size_t>{2, 3})) << "switched off, and still counted";
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[1], 0xFFFF0000);
    settings.opacity = 0.5;
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels[1], 0x80800000);
}

TEST(MapCache, FollowsThePart)
{
    MapCache cache;
    MapSettings settings{.ranges = two(), .opacity = 1.0};
    const auto result = small();
    const std::uint32_t red = 0xFFFF0000, blue = 0xFF0000FF;
    EXPECT_EQ(cache.image(result, settings, kWhole)->pixels, (std::vector<std::uint32_t>{blue, red, red, blue, 0, red}));
    EXPECT_EQ(cache.image(result, settings, {.column = 1, .row = 1, .columns = 2, .rows = 1})->pixels, (std::vector<std::uint32_t>{0, red}));
    EXPECT_EQ(cache.image(result, settings, {.columns = 4, .rows = 3})->pixels, (std::vector<std::uint32_t>{blue, red, red, red, blue, 0, red, red, blue, 0, red, red}))
        << "past the grid, the last ones again";
    EXPECT_EQ(cache.image(result, settings, {.level = 1, .columns = 2, .rows = 1})->pixels, (std::vector<std::uint32_t>{red, red})) << "the fullest of the cells";
    settings.ranges[1].on = false;
    EXPECT_EQ(cache.image(result, settings, {.level = 1, .columns = 2, .rows = 1})->pixels, (std::vector<std::uint32_t>{blue, 0})) << "that have a color";
    EXPECT_EQ(cache.image(result, settings, {.level = 2, .columns = 1, .rows = 1})->pixels, (std::vector<std::uint32_t>{blue}));
}

namespace
{
    /// A routed chip on show, with the map on: overfull or not, solid red where
    /// a cell is more than 5 % full, and solid blue elsewhere.
    struct OnShow : ::testing::Test
    {
        Chip chip;
        MapSettings map{.on = true, .ranges = {{0.0, 5.0, 0x0000FF}, {5.0, kNoEnd, 0xFF0000}}, .opacity = 1.0};

        OnShow()
        {
            chip.die({{0, 0}, {41000, 20000}});
            for (int i = 0; i < 6; ++i)
                pair("n" + std::to_string(i), {0, 2000 * i}, {20000 + 2000 * i, 8000});
            ok(route(chip.ctx, {.lowest = "M2", .highest = "M3", .cell_um = 2.0}));
            ok(set_map_settings(chip.ctx, map));
            le::WriteView view = chip.session.write();
            view.set_viewport_size(410, 200);
            view.fit_rect({{0, 0}, {41000, 20000}});
        }

        void pair(const std::string &name, le::Point from, le::Point to)
        {
            chip.add(name + "_a", chip.inv, from);
            chip.add(name + "_b", chip.inv, to);
            chip.connect(name, {name + "_a/Y", name + "_b/A"});
        }

        // How many pixels are red and blue, after checking those well inside
        // a cell against the cell's own percentage.
        std::pair<int, int> look()
        {
            const le::RenderedFrame frame = chip.session.renderer().render();
            const le::ReadView view = chip.session.read();
            const auto result = last_result(chip.ctx, view);
            const Grid &grid = result->congestion.grid;
            const std::vector<float> percent = percent_used(result->congestion, map.hidden);
            int red = 0, blue = 0, wrong = 0;
            for (int y = 0; y < frame.height; ++y)
                for (int x = 0; x < frame.width; ++x)
                {
                    const std::uint8_t *pixel = frame.data + std::size_t(y) * frame.row_bytes + std::size_t(x) * 4;
                    const bool is_red = pixel[0] == 255 && pixel[1] == 0 && pixel[2] == 0, is_blue = pixel[2] == 255 && pixel[1] == 0 && pixel[0] == 0;
                    red += is_red;
                    blue += is_blue;
                    const le::Point at = view.pixel_to_dbu(x, y);
                    const std::uint32_t column = grid.column(at.x), row = grid.row(at.y);
                    const le::Rect box = grid.box(column, row);
                    const std::int64_t inside = 300;
                    if (at.x < box.ll.x + inside || at.x > box.ur.x - inside || at.y < box.ll.y + inside || at.y > box.ur.y - inside)
                        continue;
                    const float value = percent[std::size_t(row) * grid.columns + column];
                    wrong += value < 0.0f ? is_red || is_blue : value > 5.0f ? !is_red : !is_blue;
                }
            EXPECT_EQ(wrong, 0);
            return {red, blue};
        }
    };
}

TEST_F(OnShow, ColorsEachCell)
{
    const auto [red, blue] = look();
    EXPECT_GT(red, 1000);
    EXPECT_GT(blue, 1000);
}

TEST_F(OnShow, FollowsAMirroredAndAZoomedView)
{
    for (const le::ViewFlip flip : {le::ViewFlip::HORIZONTAL, le::ViewFlip::VERTICAL, le::ViewFlip::NONE})
    {
        chip.session.write().set_view_flip(flip);
        EXPECT_GT(look().first, 1000);
    }
    chip.session.write().fit_rect({{9000, 3000}, {21000, 9000}});
    EXPECT_GT(look().first, 1000);
}

TEST_F(OnShow, FollowsTheLayersThatAreSwitchedOn)
{
    map.hidden = {"M2"};
    ok(set_map_settings(chip.ctx, map));
    const auto up = look();
    map.hidden = {"M3"};
    ok(set_map_settings(chip.ctx, map));
    EXPECT_NE(look(), up);
    map.hidden = {"M2", "M3"};
    ok(set_map_settings(chip.ctx, map));
    EXPECT_LT(look().first, 100);
}

TEST_F(OnShow, ZoomedOutAPixelHasTheColorOfItsFullestCell)
{
    // The design in 40 by 20 pixels or so, a few cells to each.
    ok(route(chip.ctx, {.lowest = "M2", .highest = "M3", .cell_um = 0.4}));
    {
        le::WriteView view = chip.session.write();
        view.set_viewport_size(40, 20);
        view.fit_rect({{0, 0}, {41000, 20000}});
    }
    const le::RenderedFrame frame = chip.session.renderer().render();
    const le::ReadView view = chip.session.read();
    const auto result = last_result(chip.ctx, view);
    const Grid &grid = result->congestion.grid;
    const std::vector<float> percent = percent_used(result->congestion);
    const auto is_red = [&](int x, int y) {
        const std::uint8_t *pixel = frame.data + std::size_t(y) * frame.row_bytes + std::size_t(x) * 4;
        return pixel[0] == 255 && pixel[1] == 0 && pixel[2] == 0;
    };
    // Every cell in the red range has a red pixel no more than two away.
    std::size_t cells = 0, lost = 0;
    for (std::uint32_t row = 0; row < grid.rows; ++row)
        for (std::uint32_t column = 0; column < grid.columns; ++column)
        {
            if (!(percent[std::size_t(row) * grid.columns + column] > 5.0f))
                continue;
            ++cells;
            const le::Rect box = grid.box(column, row);
            bool found = false;
            for (int y = 0; y < frame.height && !found; ++y)
                for (int x = 0; x < frame.width && !found; ++x)
                {
                    const le::Point at = view.pixel_to_dbu(x, y), next = view.pixel_to_dbu(x + 2, y + 2);
                    const std::int64_t near = std::abs(next.x - at.x);
                    found = is_red(x, y) && at.x >= box.ll.x - near && at.x <= box.ur.x + near && at.y >= box.ll.y - near && at.y <= box.ur.y + near;
                }
            lost += !found;
        }
    EXPECT_GT(cells, 100u);
    EXPECT_EQ(lost, 0u);
}

TEST_F(OnShow, DrawsNothingWhenOffOrOverAnotherLayout)
{
    map.on = false;
    ok(set_map_settings(chip.ctx, map));
    const le::RenderedFrame off = chip.session.renderer().render();
    const auto colored = [](const le::RenderedFrame &frame) {
        int count = 0;
        for (int y = 0; y < frame.height; ++y)
            for (int x = 0; x < frame.width; ++x)
            {
                const std::uint8_t *pixel = frame.data + std::size_t(y) * frame.row_bytes + std::size_t(x) * 4;
                count += pixel[1] == 0 && (pixel[0] == 255) != (pixel[2] == 255) && pixel[0] + pixel[2] == 255;
            }
        return count;
    };
    EXPECT_LT(colored(off), 100);
    map.on = true;
    ok(set_map_settings(chip.ctx, map));
    EXPECT_GT(colored(chip.session.renderer().render()), 10000) << "it is drawn again when only the map changed";
    {
        le::WriteView view = chip.session.write("edit");
        ok(view.create_layout({.design = chip.inv}));
        ok(view.open_layout(chip.inv));
    }
    EXPECT_LT(colored(chip.session.renderer().render()), 100);
}

TEST_F(OnShow, ClearingTheRoutesTakesTheMapAway)
{
    EXPECT_EQ(cells_in_ranges(chip.ctx, chip.session.read()).size(), 2u);
    look();
    const std::weak_ptr<const Result> result = last_result(chip.ctx, chip.session.read());
    ok(clear(chip.ctx));
    EXPECT_TRUE(result.expired()) << "its memory is free again";
    EXPECT_TRUE(cells_in_ranges(chip.ctx, chip.session.read()).empty());
    EXPECT_FALSE(chip.session.renderer().render().empty());
}

TEST_F(OnShow, RoutingAgainFreesTheLastResultWithoutDrawingTheMap)
{
    look();
    const std::weak_ptr<const Result> result = last_result(chip.ctx, chip.session.read());
    ok(route(chip.ctx, {.lowest = "M2", .highest = "M3", .cell_um = 3.0}));
    EXPECT_TRUE(result.expired());
    look();
}

TEST(MapSettings, AreSavedAndLoaded)
{
    Chip chip;
    const le::ext::SettingsSection &section = le::ext::registry().settings().at("grx");
    const MapSettings saved{.on = true, .hidden = {"M2"}, .ranges = {{5, 50.5, 0x010203, false}, {60, kNoEnd, 0xFFFFFF}}, .opacity = 0.25};
    ok(set_map_settings(chip.ctx, saved));
    const nlohmann::json json = section.save(chip.ctx);

    Chip other;
    section.load(other.ctx, nlohmann::json::parse(json.dump()), 1);
    MapSettings expected = saved;
    expected.on = false; // these are for the design that was open
    expected.hidden.clear();
    EXPECT_EQ(map_settings(other.ctx), expected);

    // What makes no sense leaves the settings alone.
    for (const char *bad : {R"({"ranges": [{"from": 50, "to": 20, "color": "#000000"}]})", R"({"opacity": 7})", R"({"ranges": [3]})", R"({"ranges": 3})",
                            R"({"ranges": [{"from": "a", "color": "#000000"}]})", R"({})"})
    {
        section.load(other.ctx, nlohmann::json::parse(bad), 1);
        EXPECT_EQ(map_settings(other.ctx), expected) << bad;
    }
}
