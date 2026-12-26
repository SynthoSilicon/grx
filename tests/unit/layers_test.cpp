#include "chip.hpp"

using namespace grx;
using namespace grx::test;

namespace
{
    std::string error_of(const std::expected<LayerRange, std::string> &range) { return range ? "no error" : range.error(); }
}

TEST(Layers, ReadsRoutingLayersLowestFirst)
{
    Chip chip;
    const le::ReadView view = chip.session.read();
    const std::vector<RoutingLayer> layers = routing_layers(view.root(), chip.technology);
    ASSERT_EQ(layers.size(), 8u);
    EXPECT_EQ(layers[0].name, "M1");
    EXPECT_TRUE(layers[0].horizontal());
    EXPECT_FALSE(layers[1].horizontal());
    EXPECT_EQ(layers[5].width, 200);
    EXPECT_EQ(layers[5].pitch, 400);
    EXPECT_EQ(layers[5].offset, 200); // half a pitch, where the LEF doesn't say
}

TEST(Layers, RangeNeedsUsableLayersOfBothDirections)
{
    Chip chip;
    {
        le::WriteView view = chip.session.write("edit");
        ok(view.create_layer({.technology = chip.technology, .name = "AP", .type = "ROUTING", .direction = le::RoutingDirection::H, .width = 100}));
        ok(view.create_layer({.technology = chip.technology, .name = "RDL", .type = "ROUTING", .direction = le::RoutingDirection::NONE}));
    }
    const le::ReadView view = chip.session.read();
    const std::vector<RoutingLayer> layers = routing_layers(view.root(), chip.technology);
    EXPECT_EQ(ok(layer_range(layers, "M2", "M5")), (LayerRange{1, 4}));
    EXPECT_EQ(error_of(layer_range(layers, "M2", "V3")), "V3 isn't a routing layer");
    EXPECT_EQ(error_of(layer_range(layers, "M5", "M2")), "the lowest layer, M5, is above the highest, M2");
    EXPECT_EQ(error_of(layer_range(layers, "M3", "M3")), "layers M3 to M3 are all horizontal");
    EXPECT_EQ(error_of(layer_range(layers, "M7", "AP")), "layer AP has no pitch");
    EXPECT_EQ(error_of(layer_range(layers, "M7", "RDL")), "layer AP has no pitch");
}

TEST(Layers, SpaceComesFromTheTable)
{
    RoutingLayer layer{.width = 100, .pitch = 200};
    EXPECT_EQ(layer.space(100, 5000), 100); // no rule: what the pitch leaves
    Chip chip;
    chip.layer_with_table("M9", {.lengths = {0, 500}, .widths = {0, 300, 1000}, .spacings = {100, 100, 120, 200, 150, 400}});
    const le::ReadView view = chip.session.read();
    layer = routing_layers(view.root(), chip.technology).back();
    EXPECT_EQ(layer.space(100, 5000), 100);
    EXPECT_EQ(layer.space(300, 5000), 100); // only wider than 300 needs more
    EXPECT_EQ(layer.space(301, 5000), 200);
    EXPECT_EQ(layer.space(301, 500), 120);
    EXPECT_EQ(layer.space(1001, 501), 400);
}

TEST(Layers, SpaceComesFromSpacingRules)
{
    Chip chip;
    {
        le::WriteView view = chip.session.write("edit");
        const le::LayerId m3 = chip.layers.at("M3");
        ok(view.create_spacing_rule({.layer = m3, .distance = 90}));
        ok(view.create_spacing_rule({.layer = m3, .distance = 250, .range_min = 500, .range_max = 2000}));
        ok(view.create_spacing_rule({.layer = m3, .distance = 700, .end_of_line_width = 100}));
    }
    const le::ReadView view = chip.session.read();
    const RoutingLayer layer = routing_layers(view.root(), chip.technology)[2];
    EXPECT_EQ(layer.space(100, 5000), 90);
    EXPECT_EQ(layer.space(500, 5000), 250);
    EXPECT_EQ(layer.space(2001, 5000), 90);
}

TEST(Layers, WideWiresTakeMoreTracks)
{
    const RoutingLayer layer{.width = 100, .pitch = 200};
    EXPECT_EQ(tracks_of(layer, {100, 100}), 1.0f);
    EXPECT_EQ(tracks_of(layer, {80, 100}), 1.0f);
    // Its edge is at 150: with 100 of space and half a wire, the next one is
    // 300 away, on the second track.
    EXPECT_EQ(tracks_of(layer, {300, 100}), 3.0f);
    EXPECT_EQ(tracks_of(layer, {100, 200}), 3.0f);
    EXPECT_EQ(tracks_of(layer, {100, 100 + 1}), 3.0f);
    EXPECT_EQ(tracks_of(layer, {400, 200}), 5.0f);
}
