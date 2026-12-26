#include "grx/limits.hpp"

#include "state.hpp"

#include <format>

namespace grx
{
    namespace
    {
        // Whether wires can be on just these layers.
        std::expected<void, std::string> check(const le::Root &root, const LayerNames &names)
        {
            const le::LayerId layer = root.get_layer_by_name(names.lowest);
            if (!root.get_layer(layer))
                return std::unexpected(std::format("there is no layer {}", names.lowest));
            const auto range = layer_range(routing_layers(root, root.get_layer(layer)->technology), names.lowest, names.highest);
            return range ? std::expected<void, std::string>{} : std::unexpected(range.error());
        }

        template <class Key>
        void set(std::map<Key, LayerNames> &all, const Key &key, const std::optional<LayerNames> &layers)
        {
            if (layers)
                all.insert_or_assign(key, *layers);
            else
                all.erase(key);
        }
    }

    Limits limits(const le::ext::ExtensionContext &ctx, const le::ext::ReadView &view)
    {
        return with_state(ctx, view.root().serial(), [](const State &state) { return state.limits; });
    }

    std::expected<void, std::string> limit_nets(const le::ext::ExtensionContext &ctx, std::span<const le::OccurrenceOf<le::NetId>> nets,
                                                const std::optional<LayerNames> &layers)
    {
        const le::ext::ReadView view = ctx.read();
        for (const le::OccurrenceOf<le::NetId> &net : nets)
            if (!view.root().get_net(net.id))
                return std::unexpected("a net to limit doesn't exist");
        if (layers)
            if (const auto checked = check(view.root(), *layers); !checked)
                return checked;
        with_state(ctx, view.root().serial(), [&](State &state) {
            for (const le::OccurrenceOf<le::NetId> &net : nets)
                set(state.limits.nets, net, layers);
        });
        return {};
    }

    std::expected<void, std::string> limit_rule(const le::ext::ExtensionContext &ctx, le::NonDefaultRuleId rule, const std::optional<LayerNames> &layers)
    {
        const le::ext::ReadView view = ctx.read();
        if (!view.root().get_non_default_rule(rule))
            return std::unexpected("the rule to limit doesn't exist");
        if (layers)
            if (const auto checked = check(view.root(), *layers); !checked)
                return checked;
        with_state(ctx, view.root().serial(), [&](State &state) { set(state.limits.rules, rule, layers); });
        return {};
    }

    std::expected<void, std::string> hold_back(const le::ext::ExtensionContext &ctx, const std::string &layer, double share)
    {
        const le::ext::ReadView view = ctx.read();
        const le::LayerData *data = view.root().get_layer(view.root().get_layer_by_name(layer));
        if (!data || data->type != "ROUTING")
            return std::unexpected(std::format("{} isn't a routing layer", layer));
        if (!(share >= 0.0 && share < 1.0))
            return std::unexpected(std::format("the share of layer {} to hold back is from 0 to less than 1, not {:g}", layer, share));
        with_state(ctx, view.root().serial(), [&](State &state) {
            if (share > 0.0)
                state.limits.held_back.insert_or_assign(layer, share);
            else
                state.limits.held_back.erase(layer);
        });
        return {};
    }

    std::expected<le::NonDefaultRuleId, std::string> rule_of(const le::Root &root, const le::FlatConnectivity &flat, le::FlatConnectivity::Index net)
    {
        le::NonDefaultRuleId found;
        for (const le::FlatConnectivity::Segment &segment : flat.segments(net))
        {
            const le::NetData *data = root.get_net(segment.net);
            const le::NonDefaultRuleData *rule = data ? root.get_non_default_rule(data->non_default_rule) : nullptr;
            if (!rule || data->non_default_rule == found)
                continue;
            if (root.get_non_default_rule(found))
                return std::unexpected(std::format("parts of it have the rules {} and {}", root.get_non_default_rule(found)->name, rule->name));
            found = data->non_default_rule;
        }
        return found;
    }

    std::expected<std::optional<LayerNames>, std::string> limits_of(const Limits &limits, const le::Root &root, const le::FlatConnectivity &flat,
                                                                    le::FlatConnectivity::Index net)
    {
        std::optional<LayerNames> found;
        if (!limits.nets.empty())
            for (const le::FlatConnectivity::Segment &segment : flat.segments(net))
            {
                const auto it = limits.nets.find(flat.segment_occurrence(segment));
                if (it == limits.nets.end() || it->second == found)
                    continue;
                if (found)
                    return std::unexpected(std::format("parts of it are limited to layers {} to {} and {} to {}", found->lowest, found->highest,
                                                       it->second.lowest, it->second.highest));
                found = it->second;
            }
        if (found || limits.rules.empty())
            return found;
        const auto rule = rule_of(root, flat, net);
        if (!rule)
            return std::unexpected(rule.error());
        if (const auto it = limits.rules.find(*rule); it != limits.rules.end())
            found = it->second;
        return found;
    }
}
