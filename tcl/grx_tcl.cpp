// grx's Tcl commands' C++ (built into the le_tcl module only): thin wrappers
// that make a context for the console's session and call the core.

#include "grx/limits.hpp"
#include "grx/map.hpp"
#include "grx/route.hpp"

#include <le/extension_tcl.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <expected>
#include <format>
#include <sstream>
#include <string>
#include <utility>
#include <variant>

namespace
{
    // Per session, never in statics.
    struct Buffers
    {
        std::string result;     // what the command returns
        std::string last_error; // why it failed
        std::string messages;   // what it prints
    };

    le::ext::ExtensionContext context() { return le::ext::ExtensionContext(le::ext::tcl_session(), "grx"); }

    // Keeps what a command has to say: 0, or 1 for an error.
    int finish(le::ext::ExtensionContext &ctx, std::expected<Buffers, std::string> done)
    {
        Buffers &buffers = ctx.data<Buffers>();
        buffers = done ? std::move(*done) : Buffers{.result = {}, .last_error = std::move(done.error()), .messages = {}};
        return done ? 0 : 1;
    }

    std::expected<std::vector<le::OccurrenceOf<le::NetId>>, std::string> nets_of(const le::ext::ReadView &view, const char *tokens)
    {
        std::vector<le::OccurrenceOf<le::NetId>> nets;
        std::istringstream lines(tokens);
        for (std::string token; std::getline(lines, token);)
        {
            auto found = view.resolve_occurrence_token(token);
            if (!found)
                return std::unexpected(found.error());
            const le::NetId *net = std::get_if<le::NetId>(&found->id);
            if (!net)
                return std::unexpected(std::format("{} isn't a net", token));
            nets.push_back({*net, std::move(found->occurrence)});
        }
        return nets;
    }

    std::expected<le::NonDefaultRuleId, std::string> rule_named(const le::ext::ReadView &view, const std::string &name)
    {
        const le::NonDefaultRuleId rule = view.root().get_non_default_rule_by_name(name);
        if (!view.root().get_non_default_rule(rule))
            return std::unexpected(std::format("there is no non-default rule {}", name));
        return rule;
    }

    std::string percent(double part, double whole) { return whole > 0.0 ? std::format("{:.1f}%", 100.0 * part / whole) : std::string(part > 0.0 ? "none open" : "-"); }

    std::string describe(const grx::Report &report)
    {
        std::string text = std::format("grx: {} net{} routed on layers {} to {}, in {} x {} cells of {:g} um\n", report.nets, report.nets == 1 ? "" : "s",
                                       report.layers.front().name, report.layers.back().name, report.columns, report.rows, report.cell_um);
        if (report.local_nets > 0)
            text += std::format("grx: {} more within one cell, which need no route\n", report.local_nets);
        if (report.left_out > 0)
            text += std::format("grx: {} left out\n", report.left_out);
        if (report.unplaced_pins > 0)
            text += std::format("grx: {} pin{} without a place left out\n", report.unplaced_pins, report.unplaced_pins == 1 ? "" : "s");
        text += std::format("grx: {:.0f} um of wire, {} vias\n", report.wire_um, report.vias);
        text += report.overfull_cells == 0 ? std::string("grx: no cell is overfull\n")
                                           : std::format("grx: {} overfull cell{}, {:.1f} tracks short in all\n", report.overfull_cells, report.overfull_cells == 1 ? "" : "s",
                                                         report.overflow);
        return text;
    }

    std::string table(const grx::Result &result, std::size_t most_areas)
    {
        const grx::Report &report = result.report;
        std::string text;
        text += std::format("{:<12} {:>12} {:>12} {:>9} {:>9} {:>10} {:>12} {:>10}\n", "Layer", "Open tracks", "Used tracks", "Used", "Overfull", "Short by", "Wire (um)", "Vias up");
        for (const grx::LayerReport &layer : report.layers)
            text += std::format("{:<12} {:>12.0f} {:>12.0f} {:>9} {:>9} {:>10.1f} {:>12.1f} {:>10}\n", layer.name, layer.open, layer.used, percent(layer.used, layer.open),
                                layer.overfull_cells, layer.overflow, layer.wire_um, layer.vias);
        const double um = result.congestion.dbu_per_um;
        const std::vector<grx::FullArea> areas = grx::full_areas(result.congestion, most_areas);
        if (areas.empty())
            return text;
        text += std::format("\n{:<44} {:>6} {:>10}  {}\n", "Overfull areas (um)", "Cells", "Short by", "Worst layer");
        for (const grx::FullArea &area : areas)
            text += std::format("{:<44} {:>6} {:>10.1f}  {}\n",
                                std::format("{:.2f} {:.2f} to {:.2f} {:.2f}", double(area.box.ll.x) / um, double(area.box.ll.y) / um, double(area.box.ur.x) / um,
                                            double(area.box.ur.y) / um),
                                area.cells, area.overflow, area.worst_layer);
        return text;
    }
}

int grx_route_cmd(const char *lowest, const char *highest, double cell_tracks, double cell_um, const char *leave_out, int allow_unplaced, int replace, int rounds)
{
    le::ext::ExtensionContext ctx = context();
    grx::Options options{.lowest = lowest,
                         .highest = highest,
                         .cell_tracks = cell_tracks,
                         .cell_um = cell_um,
                         .leave_out = {},
                         .allow_unplaced = allow_unplaced != 0,
                         .replace = replace != 0,
                         .rounds = rounds};
    {
        auto nets = nets_of(ctx.read(), leave_out);
        if (!nets)
            return finish(ctx, std::unexpected(nets.error()));
        options.leave_out = std::move(*nets);
    }
    return finish(ctx, grx::route(ctx, options).transform([](const grx::Report &report) {
        return Buffers{.result = std::to_string(report.overfull_cells), .last_error = {}, .messages = describe(report)};
    }));
}

int grx_limit_layers_cmd(const char *nets, const char *rule, const char *lowest, const char *highest)
{
    le::ext::ExtensionContext ctx = context();
    std::optional<grx::LayerNames> layers;
    if (*lowest || *highest)
        layers = {lowest, highest};
    const auto done = [&](const std::expected<void, std::string> &result) {
        return finish(ctx, result ? std::expected<Buffers, std::string>(Buffers{}) : std::unexpected(result.error()));
    };
    if (*rule)
    {
        const auto found = rule_named(ctx.read(), rule);
        return done(found ? grx::limit_rule(ctx, *found, layers) : std::unexpected(found.error()));
    }
    const auto found = nets_of(ctx.read(), nets);
    return done(found ? grx::limit_nets(ctx, *found, layers) : std::unexpected(found.error()));
}

int grx_layer_limits_cmd(const char *net, const char *rule)
{
    le::ext::ExtensionContext ctx = context();
    const auto look = [&]() -> std::expected<std::optional<grx::LayerNames>, std::string> {
        const le::ext::ReadView view = ctx.read();
        const le::Root &root = view.root();
        const grx::Limits limits = grx::limits(ctx, view);
        if (*rule)
        {
            const auto found = rule_named(view, rule);
            if (!found)
                return std::unexpected(found.error());
            const auto it = limits.rules.find(*found);
            return it == limits.rules.end() ? std::nullopt : std::optional(it->second);
        }
        const auto nets = nets_of(view, net);
        if (!nets)
            return std::unexpected(nets.error());
        if (nets->empty())
            return std::unexpected("no net was given");
        // Seen from the top of the design it is in.
        const le::OccurrenceOf<le::NetId> &wanted = nets->front();
        const le::InstanceData *first = wanted.occurrence.path.empty() ? nullptr : root.get_instance(wanted.occurrence.path.front());
        const le::SchematicId schematic = first ? first->schematic : root.get_net(wanted.id)->schematic;
        const auto flat = view.connectivity(root.get_schematic(schematic)->design);
        if (!flat)
            return std::unexpected(flat.error());
        const le::FlatConnectivity::Index at = (*flat)->net(wanted);
        if (at == le::FlatConnectivity::none)
            return std::unexpected("the net isn't in the flattened design");
        return grx::limits_of(limits, root, **flat, at);
    };
    return finish(ctx, look().transform([](const std::optional<grx::LayerNames> &found) {
        return Buffers{.result = found ? found->lowest + " " + found->highest : std::string(), .last_error = {}, .messages = {}};
    }));
}

int grx_hold_back_cmd(const char *layer, double share)
{
    le::ext::ExtensionContext ctx = context();
    return finish(ctx, grx::hold_back(ctx, layer, share).transform([] { return Buffers{}; }));
}

int grx_report_cmd(int areas)
{
    le::ext::ExtensionContext ctx = context();
    std::shared_ptr<const grx::Result> result;
    bool edited = false;
    {
        const le::ext::ReadView view = ctx.read();
        result = grx::last_result(ctx, view);
        edited = result && result->mutation_version != view.root().mutation_version();
    }
    if (!result)
        return finish(ctx, std::unexpected("nothing is routed yet: use grx_route"));
    std::string text = edited ? "The design was edited after this routing: route it again to bring this up to date.\n\n" : "";
    text += table(*result, std::size_t(std::max(areas, 0)));
    return finish(ctx, Buffers{.result = {}, .last_error = {}, .messages = std::move(text)});
}

int grx_clear_cmd()
{
    le::ext::ExtensionContext ctx = context();
    return finish(ctx, grx::clear(ctx).transform([](std::size_t count) { return Buffers{.result = std::to_string(count), .last_error = {}, .messages = {}}; }));
}

// `layers` has the name of one to show on each line, or is "all" or "none", or
// empty for what it was, as is an opacity below 0. `ranges` has one on each
// line, its start, end, color in hex and 1 or 0; empty leaves them, and
// "default" resets them.
int grx_show_congestion_cmd(int on, const char *layers, const char *ranges, double opacity)
{
    le::ext::ExtensionContext ctx = context();
    grx::MapSettings map = grx::map_settings(ctx);
    map.on = on != 0;
    if (map.on)
    {
        const auto result = grx::last_result(ctx, ctx.read());
        if (!result)
            return finish(ctx, std::unexpected("nothing is routed yet: use grx_route"));
        const std::string_view wanted = layers;
        if (!wanted.empty())
            map.hidden.clear();
        if (!wanted.empty() && wanted != "all")
        {
            for (const grx::Congestion::Layer &layer : result->congestion.layers)
                map.hidden.push_back(layer.name);
            std::istringstream lines(wanted == "none" ? "" : layers);
            for (std::string layer; std::getline(lines, layer);)
            {
                if (std::ranges::find(result->congestion.layers, layer, &grx::Congestion::Layer::name) == result->congestion.layers.end())
                    return finish(ctx, std::unexpected(std::format("{} isn't a layer of the last routing", layer)));
                std::erase(map.hidden, layer);
            }
        }
    }
    if (std::string_view(ranges) == "default")
        map.ranges = grx::default_ranges();
    else if (*ranges)
    {
        map.ranges.clear();
        std::istringstream lines(ranges);
        for (std::string from, to, color, shown_too; lines >> from >> to >> color >> shown_too;)
            map.ranges.push_back({.from = std::strtod(from.c_str(), nullptr),
                                  .to = std::strtod(to.c_str(), nullptr),
                                  .color = std::uint32_t(std::strtoul(color.c_str(), nullptr, 16)),
                                  .on = shown_too == "1"});
    }
    if (opacity >= 0.0)
        map.opacity = opacity;
    return finish(ctx, grx::set_map_settings(ctx, std::move(map)).transform([] { return Buffers{}; }));
}

int grx_congestion_ranges_cmd()
{
    le::ext::ExtensionContext ctx = context();
    const grx::MapSettings map = grx::map_settings(ctx);
    std::vector<std::size_t> cells = grx::cells_in_ranges(ctx, ctx.read());
    cells.resize(map.ranges.size());
    std::string list;
    for (std::size_t i = 0; i < map.ranges.size(); ++i)
    {
        const grx::Range &range = map.ranges[i];
        list += std::format("{}{{{:g} {:g} #{:06x} {} {}}}", i ? " " : "", range.from, range.to, range.color, range.on ? "on" : "off", cells[i]);
    }
    return finish(ctx, Buffers{.result = std::move(list), .last_error = {}, .messages = {}});
}

const char *grx_last_error_cmd() { return context().data<Buffers>().last_error.c_str(); }
const char *grx_last_result_cmd() { return context().data<Buffers>().result.c_str(); }
const char *grx_last_messages_cmd() { return context().data<Buffers>().messages.c_str(); }
