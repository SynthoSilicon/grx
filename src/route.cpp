#include "grx/route.hpp"

#include "grx/limits.hpp"
#include "grx/router.hpp"
#include "state.hpp"

#include <le/global_route.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <set>
#include <utility>

namespace grx
{
    namespace
    {
        using Flat = le::FlatConnectivity;
        using Index = Flat::Index;

        // Everything a run needs from the database, and what to write.
        struct Plan
        {
            std::uint64_t mutation_version = 0;
            le::LayoutId layout;
            std::vector<RoutingLayer> layers; // the ones routed on
            Congestion congestion;            // `used` comes later
            Problem problem;
            std::vector<le::OccurrenceOf<le::NetId>> nets; // of problem.nets
            std::vector<le::GlobalRouteId> remove;
            Report report;
        };

        std::expected<le::LayoutId, std::string> layout_of(const le::ext::ReadView &view)
        {
            const std::vector<le::LayoutId> all = view.root().get_layout_ids();
            const le::LayoutId layout = all.size() == 1 ? all.front() : view.current_layout();
            if (view.root().get_layout(layout))
                return layout;
            return std::unexpected(all.empty() ? "there is no layout: read a placed DEF first"
                                               : "there are several layouts and none is current: use current_layout");
        }

        std::string name_of(const le::ext::ReadView &view, const Flat &flat, Index net)
        {
            const Flat::Segment &segment = flat.nets()[net].canonical;
            std::string name = view.root().get_net(segment.net)->name;
            for (Index hier = segment.hier; hier != 0; hier = flat.hiers()[hier].parent)
                name = view.root().get_instance(flat.hiers()[hier].instance)->name + "/" + name;
            return name;
        }

        class Planner
        {
        public:
            Planner(const le::ext::ReadView &view, const Options &options, Limits limits)
                : view_(view), root_(view.root()), options_(options), limits_(std::move(limits))
            {
            }

            std::expected<Plan, std::string> plan()
            {
                plan_.mutation_version = root_.mutation_version();
                const auto layout = layout_of(view_);
                if (!layout)
                    return std::unexpected(layout.error());
                plan_.layout = *layout;
                const le::DesignId top = root_.get_layout(*layout)->design;
                const auto connectivity = view_.connectivity(top);
                if (!connectivity)
                    return std::unexpected(connectivity.error());
                const Flat &flat = **connectivity;
                for (const auto &step : {&Planner::find_layers, &Planner::find_nets, &Planner::find_old_routes})
                    if (const auto done = (this->*step)(flat); !done)
                        return std::unexpected(done.error());
                const PlacedPins pins(view_, flat, plan_.layout, all_layers_);
                if (const auto made = make_grid(pins); !made)
                    return std::unexpected(made.error());
                if (const auto found = find_terminals(flat, pins); !found)
                    return std::unexpected(found.error());
                find_open_tracks(flat, pins);
                return std::move(plan_);
            }

        private:
            std::expected<void, std::string> find_layers(const Flat &)
            {
                if (options_.lowest.empty() || options_.highest.empty())
                    return std::unexpected("give both the lowest and the highest layer to route on");
                const le::LayerData *layer = root_.get_layer(root_.get_layer_by_name(options_.lowest));
                if (!layer)
                    return std::unexpected(std::format("{} isn't a routing layer", options_.lowest));
                all_layers_ = routing_layers(root_, layer->technology);
                const auto range = layer_range(all_layers_, options_.lowest, options_.highest);
                if (!range)
                    return std::unexpected(range.error());
                usual_ = used_ = *range;
                const auto units = view_.units();
                if (!units)
                    return std::unexpected(units.error());
                plan_.congestion.dbu_per_um = double(root_.get_technology(layer->technology)->database_units_microns);
                return {};
            }

            // Which nets to route, with their layers and rules.
            std::expected<void, std::string> find_nets(const Flat &flat)
            {
                std::set<Index> left_out;
                for (const le::OccurrenceOf<le::NetId> &net : options_.leave_out)
                {
                    const Index at = flat.net(net);
                    if (at == Flat::none)
                        return std::unexpected("a net to leave out isn't in the current design");
                    left_out.insert(at);
                }
                std::map<LayerNames, LayerRange> ranges;
                for (Index net = 0; net < flat.nets().size(); ++net)
                {
                    if (flat.nets()[net].removed || flat.nets()[net].supply)
                        continue;
                    if (left_out.contains(net))
                    {
                        ++plan_.report.left_out;
                        for (const Flat::Segment &segment : flat.segments(net))
                            kept_nets_.insert(segment.net);
                        continue;
                    }
                    if (flat.net_pins(net).size() + flat.net_ports(net).size() < 2)
                        continue;
                    const auto wrong = [&](const std::string &what) { return std::unexpected(std::format("net {}: {}", name_of(view_, flat, net), what)); };
                    const auto rule = rule_of(root_, flat, net);
                    if (!rule)
                        return wrong(rule.error());
                    const auto names = limits_of(limits_, root_, flat, net);
                    if (!names)
                        return wrong(names.error());
                    LayerRange range = usual_;
                    if (*names)
                    {
                        const auto [known, added] = ranges.try_emplace(**names);
                        if (added)
                        {
                            const auto found = layer_range(all_layers_, (*names)->lowest, (*names)->highest);
                            if (!found)
                                return wrong(found.error());
                            known->second = *found;
                        }
                        range = known->second;
                    }
                    used_ = {std::min(used_.lowest, range.lowest), std::max(used_.highest, range.highest)};
                    const bool shielded = std::ranges::any_of(flat.segments(net), [&](const Flat::Segment &segment) { return !root_.get_net(segment.net)->shield_nets.empty(); });
                    wanted_.push_back({net, range, *rule, shielded});
                }
                return {};
            }

            std::expected<void, std::string> find_old_routes(const Flat &)
            {
                for (const le::GlobalRouteId id : root_.get_layout_global_routes(plan_.layout))
                {
                    const std::string &source = root_.get_global_route(id)->source;
                    if (source != kSource && !options_.replace)
                        return std::unexpected(std::format("this layout has global routes from {}: replace them, or delete them first", source.empty() ? "elsewhere" : source));
                    plan_.remove.push_back(id);
                }
                return {};
            }

            std::expected<void, std::string> make_grid(const PlacedPins &pins)
            {
                const std::optional<le::Rect> die = pins.die(view_);
                if (!die || die->ur.x <= die->ll.x || die->ur.y <= die->ll.y)
                    return std::unexpected("the layout has no die area");
                plan_.layers.assign(all_layers_.begin() + used_.lowest, all_layers_.begin() + used_.highest + 1);
                const std::int64_t pitch = std::ranges::min(plan_.layers, {}, &RoutingLayer::pitch).pitch;
                Congestion &congestion = plan_.congestion;
                const bool by_um = options_.cell_um > 0.0;
                const double cell = by_um ? options_.cell_um * congestion.dbu_per_um : options_.cell_tracks * double(pitch);
                // Smaller than this, there's nothing to share out in a cell.
                if (!std::isfinite(cell) || cell < 2.0 * double(pitch))
                    return std::unexpected(std::format("a grid cell needs to be at least 2 tracks wide, {:g} um", 2.0 * double(pitch) / congestion.dbu_per_um));
                const double count = double(die->ur.x - die->ll.x) / cell * (double(die->ur.y - die->ll.y) / cell);
                // They take some 15 GB with six layers, while it runs.
                constexpr double kMostCells = 64e6;
                const double across = double(std::max(die->ur.x - die->ll.x, die->ur.y - die->ll.y)) / cell;
                constexpr double kMostAcross = 60000.0; // Piece has 16 bits for each
                if (across > kMostAcross)
                    return std::unexpected(std::format("grid cells of {:g} um make {:.0f} of them in a row, and up to {:.0f} work: make them larger",
                                                       cell / congestion.dbu_per_um, across, kMostAcross));
                if (count > kMostCells)
                    return std::unexpected(std::format("grid cells of {:g} um make {:.0f} million of them, and up to {:.0f} million work: make them {:.1f} um or larger",
                                                       cell / congestion.dbu_per_um, count / 1e6, kMostCells / 1e6,
                                                       std::ceil(10.0 * cell * std::sqrt(count / kMostCells) / congestion.dbu_per_um) / 10.0));
                congestion.layout = plan_.layout;
                // A die shorter than half a cell still has one.
                congestion.grid = Grid(*die, std::llround(std::min(cell, double(std::max(die->ur.x - die->ll.x, die->ur.y - die->ll.y)))));
                Problem &problem = plan_.problem;
                problem.columns = congestion.grid.columns;
                problem.rows = congestion.grid.rows;
                for (const RoutingLayer &layer : plan_.layers)
                {
                    congestion.layers.push_back({layer.name, layer.horizontal()});
                    // A via's metal is about two pitches of its track.
                    problem.layers.push_back({layer.horizontal(), float(2.0 * double(layer.pitch) / double(congestion.grid.cell))});
                }
                problem.taken.assign(problem.layers.size() * problem.cells(), 0.0f);
                plan_.report.columns = problem.columns;
                plan_.report.rows = problem.rows;
                plan_.report.cell_um = double(congestion.grid.cell) / congestion.dbu_per_um;
                return {};
            }

            // Where each net's pins are, by grid cell.
            std::expected<void, std::string> find_terminals(const Flat &flat, const PlacedPins &pins)
            {
                const Grid &grid = plan_.congestion.grid;
                Problem &problem = plan_.problem;
                std::map<std::pair<le::NonDefaultRuleId, bool>, std::uint16_t> kinds;
                std::vector<std::pair<GridTerminal, le::Point>> at;
                for (const Wanted &net : wanted_)
                {
                    const auto wrong = [&](const std::string &what) { return std::unexpected(std::format("net {}: {}", name_of(view_, flat, net.net), what)); };
                    const std::uint32_t lowest = net.range.lowest - used_.lowest, highest = net.range.highest - used_.lowest;
                    at.clear();
                    const auto add = [&](const Terminal &terminal) {
                        // Its vias go to the nearest layer that wires may be on.
                        const auto layer = std::uint8_t(std::clamp<std::int64_t>(std::int64_t(terminal.layer) - used_.lowest, lowest, highest));
                        at.push_back({{std::uint16_t(grid.column(terminal.at.x)), std::uint16_t(grid.row(terminal.at.y)), layer, layer}, terminal.at});
                    };
                    for (const Index pin : flat.net_pins(net.net))
                    {
                        bool shapeless = false;
                        const std::optional<Terminal> terminal = pins.pin(root_, flat, pin, shapeless);
                        const auto cell = [&] { return root_.get_instance(flat.leaves()[flat.pins()[pin].leaf].instance)->name; };
                        if (terminal && shapeless)
                            return wrong(std::format("pin {} of cell {} has no shapes on a routing layer", root_.get_pin(flat.pins()[pin].pin)->name, cell()));
                        if (terminal)
                            add(*terminal);
                        else if (!options_.allow_unplaced)
                            return wrong(std::format("cell {} isn't placed", cell()));
                        else
                            ++plan_.report.unplaced_pins;
                    }
                    for (const Index port : flat.net_ports(net.net))
                        if (const std::optional<Terminal> terminal = pins.port(port))
                            add(*terminal);
                        else if (!options_.allow_unplaced)
                            return wrong(std::format("port {} isn't placed", root_.get_port(flat.ports()[port].port)->name));
                        else
                            ++plan_.report.unplaced_pins;
                    if (at.size() < 2)
                        continue;

                    const auto [kind, added] = kinds.try_emplace({net.rule, net.shielded}, std::uint16_t(problem.tracks.size()));
                    if (added)
                        problem.tracks.push_back(tracks_with(net.rule, net.shielded));
                    std::ranges::sort(at, {}, &std::pair<GridTerminal, le::Point>::first);
                    GridNet routed{.first_terminal = std::uint32_t(problem.terminals.size()),
                                   .terminal_count = 0,
                                   .lowest = std::uint8_t(lowest),
                                   .highest = std::uint8_t(highest),
                                   .tracks = kind->second};
                    for (std::size_t first = 0; first < at.size();)
                    {
                        std::size_t last = first;
                        GridTerminal terminal = at[first].first;
                        le::Rect box{at[first].second, at[first].second};
                        for (; last < at.size() && at[last].first.x == terminal.x && at[last].first.y == terminal.y; ++last)
                        {
                            terminal.high = std::max(terminal.high, at[last].first.high);
                            const le::Point &point = at[last].second;
                            box = {{std::min(box.ll.x, point.x), std::min(box.ll.y, point.y)}, {std::max(box.ur.x, point.x), std::max(box.ur.y, point.y)}};
                        }
                        take_inside(terminal, box, problem.tracks[kind->second], lowest, highest);
                        problem.terminals.push_back(terminal);
                        ++routed.terminal_count;
                        first = last;
                    }
                    if (routed.terminal_count == 1)
                    {
                        problem.terminals.pop_back();
                        ++plan_.report.local_nets;
                        continue;
                    }
                    problem.nets.push_back(routed);
                    plan_.nets.push_back(flat.net_occurrence(net.net));
                }
                plan_.report.nets = plan_.nets.size();
                return {};
            }

            // The wires that join a net's pins in one cell go on its two lowest
            // layers.
            void take_inside(const GridTerminal &cell, const le::Rect &box, const Tracks &tracks, std::uint32_t lowest, std::uint32_t highest)
            {
                Problem &problem = plan_.problem;
                for (const bool across : {true, false})
                    for (std::uint32_t layer = lowest; layer <= highest; ++layer)
                        if (problem.layers[layer].horizontal == across)
                        {
                            const std::int64_t length = across ? box.ur.x - box.ll.x : box.ur.y - box.ll.y;
                            problem.taken[problem.at(layer, cell.x, cell.y)] += tracks[layer] * float(double(length) / double(plan_.congestion.grid.cell));
                            break;
                        }
            }

            Tracks tracks_with(le::NonDefaultRuleId rule, bool shielded) const
            {
                Tracks tracks;
                for (const RoutingLayer &layer : plan_.layers)
                {
                    WireNeeds needs{.width = layer.width, .space = 0};
                    if (root_.get_non_default_rule(rule))
                        for (const le::NonDefaultRuleLayerId id : root_.get_non_default_rule_layers(rule))
                            if (const le::NonDefaultRuleLayerData &data = *root_.get_non_default_rule_layer(id); data.layer_name == layer.name)
                                needs = {.width = data.width.value_or(layer.width), .space = data.spacing.value_or(0)};
                    needs.space = std::max(needs.space, layer.space(needs.width, plan_.congestion.grid.cell));
                    // A shield on each side takes a track.
                    tracks.push_back(tracks_of(layer, needs) + (shielded ? 2.0f : 0.0f));
                }
                return tracks;
            }

            void find_open_tracks(const Flat &, const PlacedPins &pins)
            {
                const auto keeps = [&](le::RouteId route) { return kept_nets_.contains(root_.get_route(route)->net); };
                Congestion &congestion = plan_.congestion;
                congestion.open = open_tracks(view_, pins, plan_.layout, all_layers_, used_, congestion.grid, keeps);
                const std::size_t cells = plan_.problem.cells();
                for (std::size_t layer = 0; layer < plan_.layers.size(); ++layer)
                    if (const auto share = limits_.held_back.find(plan_.layers[layer].name); share != limits_.held_back.end())
                        for (std::size_t cell = 0; cell < cells; ++cell)
                            congestion.open[layer * cells + cell] *= float(1.0 - share->second);
                plan_.problem.open = congestion.open;
            }

            struct Wanted
            {
                Index net;
                LayerRange range;
                le::NonDefaultRuleId rule;
                bool shielded;
            };

            const le::ext::ReadView &view_;
            const le::Root &root_;
            const Options &options_;
            const Limits limits_;
            std::vector<RoutingLayer> all_layers_;
            LayerRange usual_, used_; // of most nets, and of any
            std::vector<Wanted> wanted_;
            std::set<le::NetId> kept_nets_; // whose wiring is in the way
            Plan plan_;
        };

        // The routes as the database has them; adds up their wires and vias.
        std::expected<std::vector<le::GlobalRouteData>, std::string> to_database(const le::Root &root, Plan &plan, const std::vector<GridRoute> &routes)
        {
            const Grid &grid = plan.congestion.grid;
            std::vector<le::GlobalRouteData> all;
            all.reserve(routes.size());
            for (std::size_t net = 0; net < routes.size(); ++net)
            {
                le::ext::GlobalRouteBuilder builder;
                for (const Piece &piece : routes[net])
                {
                    const le::Point from = grid.middle(piece.x1, piece.y1), to = grid.middle(piece.x2, piece.y2);
                    if (!piece.via())
                    {
                        builder.add_wire(plan.layers[piece.layer1].id, from, to);
                        plan.report.layers[piece.layer1].wire_um += double(to.x - from.x + to.y - from.y) / plan.congestion.dbu_per_um;
                        continue;
                    }
                    builder.add_via(plan.layers[piece.layer1].id, plan.layers[piece.layer2].id, from);
                    for (std::size_t layer = piece.layer1; layer < piece.layer2; ++layer)
                        ++plan.report.layers[layer].vias;
                }
                auto data = builder.data(root, plan.layout, plan.nets[net], kSource);
                if (!data)
                    return std::unexpected(data.error());
                all.push_back(std::move(*data));
            }
            return all;
        }

        void add_up(Plan &plan)
        {
            const Congestion &congestion = plan.congestion;
            const std::size_t cells = std::size_t(congestion.grid.columns) * congestion.grid.rows;
            Report &report = plan.report;
            for (std::size_t layer = 0; layer < report.layers.size(); ++layer)
            {
                LayerReport &sum = report.layers[layer];
                for (std::size_t cell = layer * cells; cell < (layer + 1) * cells; ++cell)
                {
                    sum.open += congestion.open[cell];
                    sum.used += congestion.used[cell];
                    if (const float over = overflow_of(congestion.open[cell], congestion.used[cell]); over > 0.0f)
                    {
                        ++sum.overfull_cells;
                        sum.overflow += over;
                    }
                }
                report.overfull_cells += sum.overfull_cells;
                report.overflow += sum.overflow;
                report.wire_um += sum.wire_um;
                report.vias += sum.vias;
            }
        }
    }

    std::expected<Report, std::string> route(le::ext::ExtensionContext &ctx, const Options &options)
    {
        // The session is only locked for reading, and not at all while the
        // routes are found, so the GUI keeps drawing.
        auto plan = [&]() -> std::expected<Plan, std::string> {
            const le::ext::ReadView view = ctx.read();
            return Planner(view, options, limits(ctx, view)).plan();
        }();
        if (!plan)
            return std::unexpected(plan.error());
        auto solution = solve(plan->problem, {.rounds = options.rounds});
        if (!solution)
            return std::unexpected(solution.error());
        plan->congestion.used = std::move(solution->used);
        plan->report.rounds = solution->rounds.size() - 1;
        for (const RoutingLayer &layer : plan->layers)
            plan->report.layers.push_back({.name = layer.name});
        if (options.found)
            options.found();

        std::uint64_t database = 0, version = 0;
        {
            le::ext::WriteView view = ctx.write("grx_route");
            if (view.root().mutation_version() != plan->mutation_version)
                return std::unexpected("the design was edited while it was being routed: route it again");
            database = view.root().serial();
            auto routes = to_database(view.root(), *plan, solution->routes);
            if (!routes)
                return std::unexpected(routes.error());
            if (const auto removed = view.delete_global_route_batch(plan->remove); !removed)
            {
                view.fail();
                return std::unexpected(removed.error());
            }
            if (const auto created = view.create_global_route_batch(std::move(*routes)); !created)
            {
                view.fail();
                return std::unexpected(created.error());
            }
            version = view.root().mutation_version();
        }
        add_up(*plan);
        const auto result = std::make_shared<const Result>(std::move(plan->congestion), std::move(plan->report), version);
        with_state(ctx, database, [&](State &state) {
            state.result = result;
            state.map_cache = {}; // it holds the last result, a gigabyte for a large die
        });
        ctx.request_redraw(); // the congestion map
        return result->report;
    }

    std::expected<std::size_t, std::string> clear(le::ext::ExtensionContext &ctx)
    {
        std::uint64_t database = 0;
        le::LayoutId layout;
        std::vector<le::GlobalRouteId> ours;
        {
            le::ext::WriteView view = ctx.write("grx_clear");
            const le::Root &root = view.root();
            const std::vector<le::LayoutId> all = root.get_layout_ids();
            layout = all.size() == 1 ? all.front() : view.current_layout();
            if (!root.get_layout(layout))
                return std::unexpected(all.empty() ? "there is no layout" : "there are several layouts and none is current: use current_layout");
            for (const le::GlobalRouteId id : root.get_layout_global_routes(layout))
                if (root.get_global_route(id)->source == kSource)
                    ours.push_back(id);
            if (const auto removed = view.delete_global_route_batch(ours); !removed)
            {
                view.fail();
                return std::unexpected(removed.error());
            }
            database = root.serial();
        }
        with_state(ctx, database, [&](State &state) {
            if (!state.result || state.result->congestion.layout != layout)
                return;
            state.result.reset();
            state.map_cache = {};
        });
        ctx.request_redraw();
        return ours.size();
    }

    std::shared_ptr<const Result> last_result(const le::ext::ExtensionContext &ctx, const le::ext::ReadView &view)
    {
        return with_state(ctx, view.root().serial(), [](const State &state) { return state.result; });
    }

    std::vector<FullArea> full_areas(const Congestion &congestion, std::size_t most)
    {
        const Grid &grid = congestion.grid;
        const std::size_t cells = std::size_t(grid.columns) * grid.rows;
        std::vector<float> over(cells);
        for (std::size_t at = 0; at < congestion.open.size(); ++at)
            over[at % cells] += overflow_of(congestion.open[at], congestion.used[at]);

        std::vector<FullArea> areas;
        std::vector<std::size_t> area;
        for (std::size_t start = 0; start < cells; ++start)
        {
            if (over[start] <= 0.0f)
                continue;
            area.assign(1, start);
            over[start] = 0.0f;
            FullArea found{.box = grid.box(std::uint32_t(start % grid.columns), std::uint32_t(start / grid.columns))};
            std::vector<double> by_layer(congestion.layers.size());
            for (std::size_t i = 0; i < area.size(); ++i)
            {
                const std::size_t x = area[i] % grid.columns, y = area[i] / grid.columns;
                const le::Rect box = grid.box(std::uint32_t(x), std::uint32_t(y));
                found.box = {{std::min(found.box.ll.x, box.ll.x), std::min(found.box.ll.y, box.ll.y)}, {std::max(found.box.ur.x, box.ur.x), std::max(found.box.ur.y, box.ur.y)}};
                for (std::size_t layer = 0; layer < by_layer.size(); ++layer)
                    by_layer[layer] += overflow_of(congestion.open[layer * cells + area[i]], congestion.used[layer * cells + area[i]]);
                const auto reach = [&](bool there, std::size_t to) {
                    if (!there || over[to] <= 0.0f)
                        return;
                    over[to] = 0.0f;
                    area.push_back(to);
                };
                reach(x > 0, area[i] - 1);
                reach(x + 1 < grid.columns, area[i] + 1);
                reach(y > 0, area[i] - grid.columns);
                reach(y + 1 < grid.rows, area[i] + grid.columns);
            }
            found.cells = area.size();
            for (const double each : by_layer)
                found.overflow += each;
            found.worst_layer = congestion.layers[std::size_t(std::ranges::max_element(by_layer) - by_layer.begin())].name;
            areas.push_back(std::move(found));
        }
        std::ranges::stable_sort(areas, std::ranges::greater(), &FullArea::overflow);
        areas.resize(std::min(areas.size(), most));
        return areas;
    }
}
