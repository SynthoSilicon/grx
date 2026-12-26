// Routing a design of the database's, and the layers that nets keep to.

#include "chip.hpp"

#include "grx/limits.hpp"
#include "grx/route.hpp"

#include <le/global_route.hpp>

#include <algorithm>
#include <random>
#include <set>

using namespace grx;
using namespace grx::test;

namespace
{
    struct Routing : ::testing::Test
    {
        Chip chip;
        Options options{.lowest = "M2", .highest = "M5", .cell_um = 2.0};

        Routing() { chip.die({{0, 0}, {40000, 40000}}); }

        Report run() { return ok(route(chip.ctx, options)); }
        std::string error()
        {
            const auto report = route(chip.ctx, options);
            return report ? "no error" : report.error();
        }

        /// The routes by net, each checked.
        std::map<le::OccurrenceOf<le::NetId>, le::GlobalRouteData> routes(const std::string &source = "grx")
        {
            const le::ReadView view = chip.session.read();
            std::map<le::OccurrenceOf<le::NetId>, le::GlobalRouteData> found;
            for (const le::GlobalRouteId id : view.root().get_layout_global_routes(chip.layout))
            {
                const le::GlobalRouteData &data = *view.root().get_global_route(id);
                EXPECT_EQ(data.source, source);
                EXPECT_EQ(le::edit::check_global_route(view.root(), data), std::nullopt);
                EXPECT_TRUE(found.emplace(data.net, data).second) << "two routes for one net";
            }
            return found;
        }
        /// The layers a net's wires are on.
        std::set<std::string> wire_layers(le::NetId net)
        {
            const auto all = routes();
            const auto it = all.find({net, {}});
            std::set<std::string> names;
            if (it == all.end())
                return names;
            const le::ReadView view = chip.session.read();
            for (const unsigned int layer : it->second.wire_layer)
                names.insert(view.root().get_layer(it->second.layers[layer])->name);
            return names;
        }

        le::NetId pair(const std::string &name, le::Point from, le::Point to)
        {
            chip.add(name + "_a", chip.inv, from);
            chip.add(name + "_b", chip.inv, to);
            return chip.connect(name, {name + "_a/Y", name + "_b/A"});
        }

        void many(int count)
        {
            std::mt19937 random(7);
            for (int i = 0; i < count; ++i)
            {
                const auto place = [&] { return le::Point{std::int64_t(random() % 19) * 2000, std::int64_t(random() % 19) * 2000}; };
                pair("n" + std::to_string(i), place(), place());
            }
        }
    };
}

TEST_F(Routing, WritesWiresBetweenCellMiddles)
{
    // Y at (1.5, 1) of the first, A at (0.5, 1) of the second: cells (0, 0)
    // and (10, 0) of the grid.
    const le::NetId net = pair("n", {0, 0}, {20000, 0});
    const Report report = run();
    EXPECT_EQ(report.nets, 1u);
    EXPECT_EQ(report.columns, 20u);
    EXPECT_DOUBLE_EQ(report.wire_um, 20.0);
    EXPECT_EQ(report.vias, 2u); // up from M2 to M3, and down
    EXPECT_EQ(report.overfull_cells, 0u);
    ASSERT_EQ(report.layers.size(), 4u);
    EXPECT_EQ(report.layers[1].name, "M3");
    EXPECT_DOUBLE_EQ(report.layers[1].wire_um, 20.0);
    const auto all = routes();
    ASSERT_EQ(all.size(), 1u);
    const le::GlobalRouteData &data = all.begin()->second;
    EXPECT_EQ(data.net, (le::OccurrenceOf<le::NetId>{net, {}}));
    ASSERT_EQ(data.wire_x1.size(), 1u);
    EXPECT_EQ(data.wire_x1[0], 1000);
    EXPECT_EQ(data.wire_x2[0], 21000);
    EXPECT_EQ(data.wire_y1[0], 1000);
    EXPECT_TRUE(data.wire_width.empty());
}

TEST_F(Routing, NetsInOneCellHaveNoRoute)
{
    options.cell_um = 10.0;
    pair("n", {0, 0}, {4000, 0});
    const Report report = run();
    EXPECT_EQ(report.nets, 0u);
    EXPECT_EQ(report.local_nets, 1u);
    EXPECT_TRUE(routes().empty());
    // Its pins, 3 um apart, take part of a track on M3 all the same.
    EXPECT_NEAR(report.layers[1].used, 0.3, 1e-3);
}

TEST_F(Routing, SuppliesAndNetsLeftOutHaveNoRoute)
{
    const le::NetId out = pair("out", {0, 0}, {20000, 0});
    const le::NetId supply = pair("vdd", {0, 4000}, {20000, 4000});
    ok(chip.session.write("edit").update_net(supply, {.use = le::SignalUse::POWER}));
    const le::NetId in = pair("in", {0, 8000}, {20000, 8000});
    options.leave_out = {{out, {}}};
    const Report report = run();
    EXPECT_EQ(report.nets, 1u);
    EXPECT_EQ(report.left_out, 1u);
    EXPECT_FALSE(wire_layers(in).empty());
}

TEST_F(Routing, WiringOfNetsLeftOutIsInTheWay)
{
    const le::NetId out = pair("out", {0, 0}, {20000, 0});
    {
        le::WriteView view = chip.session.write("edit");
        const le::RouteId wiring = ok(view.create_route({.layout = chip.layout, .name = "out", .net = out}));
        le::ShapeData data{.owner = le::ShapeOwner::route(wiring), .layer = chip.layers.at("M3")};
        data.rects = std::vector<le::Rect>{{{0, 850}, {20000, 1150}}};
        ok(view.create_shape(std::move(data)));
    }
    pair("in", {0, 8000}, {20000, 8000});
    const double all = run().layers[1].open;
    options.leave_out = {{out, {}}};
    EXPECT_NEAR(run().layers[1].open, all - 2.0 * 10.0, 1.0);
}

TEST_F(Routing, PortsArePinsToo)
{
    chip.add("u", chip.inv, {0, 0});
    const le::NetId net = chip.connect("n", {"u/A"});
    chip.port("p", net, {30000, 30000});
    EXPECT_EQ(run().nets, 1u);
    EXPECT_EQ(routes().size(), 1u);
}

TEST_F(Routing, RoutingAgainReplacesItsOwnRoutes)
{
    const le::NetId net = pair("n", {0, 0}, {20000, 0});
    run();
    chip.move("n_b", {30000, 0});
    EXPECT_DOUBLE_EQ(run().wire_um, 30.0);
    const auto all = routes();
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all.begin()->second.wire_x2[0], 31000);
    // A net that went into one cell loses its route.
    chip.move("n_b", {0, 0});
    run();
    EXPECT_TRUE(wire_layers(net).empty());
    EXPECT_TRUE(routes().empty());
}

TEST_F(Routing, OneUndoTakesARunBack)
{
    pair("n", {0, 0}, {20000, 0});
    run();
    const auto first = routes();
    chip.move("n_b", {30000, 0});
    options.lowest = "M4";
    run();
    ok(chip.session.write().undo());
    const auto back = routes();
    ASSERT_EQ(back.size(), 1u);
    EXPECT_EQ(back.begin()->second.wire_x2[0], first.begin()->second.wire_x2[0]);
    ok(chip.session.write().redo());
    EXPECT_EQ(routes().begin()->second.wire_x2[0], 31000);
}

TEST_F(Routing, OtherRoutersRoutesStayUnlessReplaced)
{
    const le::NetId net = pair("n", {0, 0}, {20000, 0});
    {
        le::WriteView view = chip.session.write("edit");
        le::ext::GlobalRouteBuilder other;
        other.add_wire(chip.layers.at("M3"), {0, 0}, {5000, 0});
        ok(other.create(view, chip.layout, {net, {}}, "theirs"));
    }
    EXPECT_EQ(error(), "this layout has global routes from theirs: replace them, or delete them first");
    EXPECT_EQ(ok(clear(chip.ctx)), 0u);
    EXPECT_EQ(routes("theirs").size(), 1u);
    options.replace = true;
    run();
    EXPECT_EQ(routes().size(), 1u);
}

TEST_F(Routing, ClearRemovesRoutesAndCongestion)
{
    pair("n", {0, 0}, {20000, 0});
    run();
    EXPECT_NE(last_result(chip.ctx, chip.session.read()), nullptr);
    EXPECT_EQ(ok(clear(chip.ctx)), 1u);
    EXPECT_TRUE(routes().empty());
    EXPECT_EQ(last_result(chip.ctx, chip.session.read()), nullptr);
}

TEST_F(Routing, ClearingAnotherLayoutKeepsTheCongestion)
{
    pair("n", {0, 0}, {20000, 0});
    run();
    {
        le::WriteView view = chip.session.write("edit");
        const le::DesignId other = ok(view.create_design({.library = chip.library, .name = "other"}));
        ok(view.create_layout({.design = other}));
        ok(view.open_layout(other));
    }
    EXPECT_EQ(ok(clear(chip.ctx)), 0u);
    EXPECT_NE(last_result(chip.ctx, chip.session.read()), nullptr);
    ok(chip.session.write("edit").open_layout(chip.top));
    EXPECT_EQ(ok(clear(chip.ctx)), 1u);
    EXPECT_EQ(last_result(chip.ctx, chip.session.read()), nullptr);
}

TEST_F(Routing, CongestionIsWhatTheReportAddsUp)
{
    many(150);
    options.highest = "M3";
    const Report report = run();
    const auto result = last_result(chip.ctx, chip.session.read());
    ASSERT_NE(result, nullptr);
    const Congestion *map = &result->congestion;
    ASSERT_EQ(map->layers.size(), 2u);
    ASSERT_EQ(map->open.size(), 2u * 400u);
    double used = 0.0;
    for (std::size_t cell = 0; cell < 400; ++cell)
        used += map->used[cell];
    EXPECT_NEAR(used, report.layers[0].used, 1e-3);
    // Wire through ten cells of 2 um for each 20 um, and vias.
    EXPECT_GT(used, report.layers[0].wire_um / 2.0);
}

TEST_F(Routing, EveryNetOfABusyDesignIsRouted)
{
    many(400);
    const Report report = run();
    EXPECT_EQ(report.nets + report.local_nets, 400u);
    EXPECT_EQ(routes().size(), report.nets);
    EXPECT_EQ(report.overfull_cells, 0u);
}

TEST_F(Routing, HeldBackTracksAreNotOpen)
{
    pair("n", {0, 0}, {20000, 0});
    const double all = run().layers[0].open;
    ok(hold_back(chip.ctx, "M2", 0.25));
    EXPECT_NEAR(run().layers[0].open, 0.75 * all, 0.01);
    ok(hold_back(chip.ctx, "M2", 0.0));
    EXPECT_DOUBLE_EQ(run().layers[0].open, all);
    EXPECT_FALSE(hold_back(chip.ctx, "M2", 1.0));
    EXPECT_FALSE(hold_back(chip.ctx, "V2", 0.5));
}

TEST_F(Routing, LimitsMayGoAboveTheUsualLayers)
{
    const le::NetId clock = pair("clock", {0, 0}, {20000, 20000}), other = pair("n", {0, 4000}, {20000, 24000});
    const std::vector<le::OccurrenceOf<le::NetId>> nets{{clock, {}}};
    ok(limit_nets(chip.ctx, nets, LayerNames{"M6", "M7"}));
    run();
    EXPECT_EQ(wire_layers(clock), (std::set<std::string>{"M6", "M7"}));
    for (const std::string &layer : wire_layers(other))
        EXPECT_TRUE(layer >= "M2" && layer <= "M5") << layer;
    ok(limit_nets(chip.ctx, nets, std::nullopt));
    run();
    for (const std::string &layer : wire_layers(clock))
        EXPECT_LE(layer, "M5");
}

TEST_F(Routing, ANetsOwnLimitsWinOverItsRules)
{
    const le::NetId a = pair("a", {0, 0}, {20000, 20000}), b = pair("b", {0, 4000}, {20000, 24000});
    le::NonDefaultRuleId rule;
    {
        le::WriteView view = chip.session.write("edit");
        rule = ok(view.create_non_default_rule({.technology = chip.technology, .name = "wide"}));
        ok(view.update_net(a, {.non_default_rule = rule}));
        ok(view.update_net(b, {.non_default_rule = rule}));
    }
    ok(limit_rule(chip.ctx, rule, LayerNames{"M6", "M7"}));
    ok(limit_nets(chip.ctx, std::vector<le::OccurrenceOf<le::NetId>>{{a, {}}}, LayerNames{"M3", "M4"}));
    run();
    EXPECT_EQ(wire_layers(a), (std::set<std::string>{"M3", "M4"}));
    EXPECT_EQ(wire_layers(b), (std::set<std::string>{"M6", "M7"}));
}

TEST_F(Routing, OtherExtensionsReadTheLimits)
{
    const le::NetId net = pair("n", {0, 0}, {20000, 0});
    ok(limit_nets(chip.ctx, std::vector<le::OccurrenceOf<le::NetId>>{{net, {}}}, LayerNames{"M3", "M4"}));
    const le::ext::ExtensionContext other(chip.session.handle(), "another");
    const le::ReadView view = chip.session.read();
    const auto flat = ok(view.connectivity(chip.top));
    const auto found = ok(limits_of(limits(other, view), view.root(), *flat, flat->net({net, {}})));
    EXPECT_EQ(found, (LayerNames{"M3", "M4"}));
}

TEST_F(Routing, WideNetsTakeTheTracksOfTheirRule)
{
    const le::NetId net = pair("n", {0, 0}, {20000, 0});
    options.lowest = "M2";
    options.highest = "M3";
    const double thin = run().layers[1].used;
    {
        le::WriteView view = chip.session.write("edit");
        const le::NonDefaultRuleId rule = ok(view.create_non_default_rule({.technology = chip.technology, .name = "wide"}));
        ok(view.create_non_default_rule_layer({.non_default_rule = rule, .layer_name = "M3", .width = 300}));
        ok(view.update_net(net, {.non_default_rule = rule}));
    }
    EXPECT_NEAR(run().layers[1].used, 3.0 * thin, 0.01);
    ok(chip.session.write("edit").update_net(net, {.shield_nets = std::vector<std::string>{"VSS"}}));
    EXPECT_NEAR(run().layers[1].used, 5.0 * thin, 0.01);
}

TEST_F(Routing, SaysWhatIsWrong)
{
    pair("n", {0, 0}, {20000, 0});
    const Options good = options;
    options.lowest.clear();
    EXPECT_EQ(error(), "give both the lowest and the highest layer to route on");
    options = good;
    options.highest = "M9";
    EXPECT_EQ(error(), "M9 isn't a routing layer");
    options = good;
    options.cell_um = 0.1;
    EXPECT_EQ(error(), "a grid cell needs to be at least 2 tracks wide, 0.4 um");
    options = good;
    chip.change("n_b", {.placement_status = le::PlacementStatus::UNPLACED});
    EXPECT_EQ(error(), "net n: cell n_b isn't placed");
    EXPECT_TRUE(routes().empty());
    options.allow_unplaced = true;
    EXPECT_EQ(run().unplaced_pins, 1u);
}

TEST_F(Routing, RefusesMoreCellsInARowThanARouteCanHold)
{
    Chip longer;
    longer.die({{0, 0}, {40000000, 10000}});
    options.cell_um = 0.5; // 80000 by 20 cells
    const auto report = route(longer.ctx, options);
    ASSERT_FALSE(report);
    EXPECT_EQ(report.error(), "grid cells of 0.5 um make 80000 of them in a row, and up to 60000 work: make them larger");
}

TEST_F(Routing, WritesNothingIfTheDesignWasEditedMeanwhile)
{
    pair("n", {0, 0}, {20000, 0});
    run();
    const auto ids = [&] { return chip.session.read().root().get_layout_global_routes(chip.layout); };
    const auto before = ids();
    const auto result = last_result(chip.ctx, chip.session.read());
    options.found = [&] { chip.add("late", chip.inv, {8000, 8000}); };
    EXPECT_EQ(error(), "the design was edited while it was being routed: route it again");
    EXPECT_EQ(ids(), before);
    EXPECT_EQ(last_result(chip.ctx, chip.session.read()), result);
}

TEST(FullAreas, JoinsCellsThatTouch)
{
    Congestion congestion{.grid = Grid({{0, 0}, {50, 30}}, 10), .layers = {{"M2", false}, {"M3", true}}};
    congestion.open.assign(30, 4.0f);
    congestion.used.assign(30, 4.0f);
    congestion.used[congestion.at(0, 0, 0)] = 5.0f;
    congestion.used[congestion.at(1, 1, 0)] = 6.0f; // beside it, on the other layer
    congestion.used[congestion.at(0, 4, 2)] = 9.0f; // apart
    const std::vector<FullArea> areas = full_areas(congestion, 10);
    ASSERT_EQ(areas.size(), 2u);
    EXPECT_EQ(areas[0].box, (le::Rect{{40, 20}, {50, 30}}));
    EXPECT_FLOAT_EQ(float(areas[0].overflow), 5.0f);
    EXPECT_EQ(areas[1].box, (le::Rect{{0, 0}, {20, 10}}));
    EXPECT_EQ(areas[1].cells, 2u);
    EXPECT_EQ(areas[1].worst_layer, "M3");
    EXPECT_EQ(full_areas(congestion, 1).size(), 1u);
}
