#include "grx/layers.hpp"

#include <algorithm>
#include <format>
#include <limits>

namespace grx
{
    namespace
    {
        constexpr std::int64_t kNoLimit = std::numeric_limits<std::int64_t>::max();

        std::vector<RoutingLayer::Space> spaces_of(const le::Root &root, le::LayerId id, const le::LayerData &layer)
        {
            std::vector<RoutingLayer::Space> spaces;
            // A table's first row and column are for all widths and lengths,
            // and the others for more than what they say.
            const auto more_than = [](std::size_t row, std::int64_t value) { return row == 0 ? 0 : value + 1; };
            if (const auto &table = layer.spacing_table_parallel_run_length)
                for (std::size_t w = 0; w < table->widths.size(); ++w)
                    for (std::size_t l = 0; l < table->lengths.size(); ++l)
                        if (const std::size_t at = w * table->lengths.size() + l; at < table->spacings.size())
                            spaces.push_back({more_than(w, table->widths[w]), kNoLimit, more_than(l, table->lengths[l]), table->spacings[at]});
            const auto &two_widths = root.get_layer_spacing_table_two_widths(id);
            for (std::size_t row = 0; row < two_widths.size(); ++row)
                // Beside a wire as wide as the table's first.
                if (const le::TwoWidthsSpacingEntryData &entry = *root.get_two_widths_spacing_entry(two_widths[row]); !entry.spacings.empty())
                    spaces.push_back({more_than(row, entry.width), kNoLimit, entry.prl ? *entry.prl + 1 : 0, entry.spacings.front()});
            if (!spaces.empty())
                return spaces;
            for (const le::SpacingRuleId rule_id : root.get_layer_spacing_rules(id))
            {
                const le::SpacingRuleData &rule = *root.get_spacing_rule(rule_id);
                // Those for ends, notches and one net's own shapes don't keep
                // wires from passing.
                if (rule.end_of_line_width || rule.same_net || rule.notch_length || rule.end_of_notch_width || rule.length_threshold)
                    continue;
                if (rule.range_min)
                    spaces.push_back({*rule.range_min, rule.range_max.value_or(kNoLimit), 0, rule.distance});
                else
                    spaces.push_back({0, kNoLimit, 0, rule.distance});
            }
            return spaces;
        }
    }

    std::int64_t RoutingLayer::space(std::int64_t width, std::int64_t length) const
    {
        std::int64_t most = 0;
        for (const Space &each : spaces)
            if (width >= each.least_width && width <= each.most_width && length >= each.least_length)
                most = std::max(most, each.space);
        return spaces.empty() ? std::max<std::int64_t>(pitch - this->width, 0) : most;
    }

    std::vector<RoutingLayer> routing_layers(const le::Root &root, le::TechnologyId technology)
    {
        std::vector<RoutingLayer> layers;
        for (const le::LayerId id : root.get_technology_layers(technology))
        {
            const le::LayerData &layer = *root.get_layer(id);
            if (layer.type != "ROUTING")
                continue;
            RoutingLayer routing{.id = id, .name = layer.name, .direction = layer.direction, .width = layer.width.value_or(0)};
            const bool across = routing.horizontal();
            const auto part = [&](const le::Point &point) { return across ? point.y : point.x; };
            routing.pitch = layer.pitch ? *layer.pitch : layer.pitch_xy ? part(*layer.pitch_xy) : 0;
            routing.offset = layer.offset ? *layer.offset : layer.offset_xy ? part(*layer.offset_xy) : routing.pitch / 2;
            routing.spaces = spaces_of(root, id, layer);
            layers.push_back(std::move(routing));
        }
        return layers;
    }

    std::expected<LayerRange, std::string> layer_range(const std::vector<RoutingLayer> &layers, const std::string &lowest, const std::string &highest)
    {
        LayerRange range;
        for (const auto &[name, at] : {std::pair{&lowest, &range.lowest}, std::pair{&highest, &range.highest}})
        {
            const auto found = std::ranges::find(layers, *name, &RoutingLayer::name);
            if (found == layers.end())
                return std::unexpected(std::format("{} isn't a routing layer", *name));
            *at = std::uint32_t(found - layers.begin());
        }
        if (range.lowest > range.highest)
            return std::unexpected(std::format("the lowest layer, {}, is above the highest, {}", lowest, highest));
        bool across = false, up = false;
        for (std::uint32_t at = range.lowest; at <= range.highest; ++at)
        {
            const RoutingLayer &layer = layers[at];
            if (layer.direction != le::RoutingDirection::H && layer.direction != le::RoutingDirection::V)
                return std::unexpected(std::format("layer {} is neither horizontal nor vertical", layer.name));
            if (layer.width <= 0 || layer.pitch <= 0)
                return std::unexpected(std::format("layer {} has no {}", layer.name, layer.width <= 0 ? "width" : "pitch"));
            (layer.horizontal() ? across : up) = true;
        }
        if (!across || !up)
            return std::unexpected(std::format("layers {} to {} are all {}", lowest, highest, across ? "horizontal" : "vertical"));
        return range;
    }

    float tracks_of(const RoutingLayer &layer, const WireNeeds &needs)
    {
        if (needs.width <= layer.width && needs.space <= layer.space(layer.width, kNoLimit))
            return 1.0f;
        // The tracks on each side that the layer's own wires can't be on, and
        // its own.
        const std::int64_t reach = needs.width / 2 + needs.space + layer.width / 2;
        const std::int64_t side = (reach + layer.pitch - 1) / layer.pitch - 1;
        return float(1 + 2 * std::max<std::int64_t>(side, 0));
    }
}
