#include "grx/map.hpp"
#include "map_overlay.hpp"

#include <le/extension.hpp>
#include <json.hpp>

#include <cstdint>
#include <cstdlib>
#include <format>
#include <limits>
#include <string>
#include <utility>

static_assert(LE_EXTENSION_API_VERSION == 1, "grx targets extension API v1");

namespace
{
    constexpr std::pair<grx::Shown, const char *> kShown[] = {{grx::Shown::WORST, "worst"}, {grx::Shown::HORIZONTAL, "horizontal"}, {grx::Shown::VERTICAL, "vertical"}};

    // Whether the map is on isn't saved, nor a single layer: both are about
    // the design that is open.
    nlohmann::json save(le::ext::ExtensionContext &ctx)
    {
        const grx::MapSettings map = grx::map_settings(ctx);
        nlohmann::json section = {{"opacity", map.opacity}, {"ranges", nlohmann::json::array()}};
        for (const auto &[shown, name] : kShown)
            if (map.shown == shown)
                section["shown"] = name;
        for (const grx::Range &range : map.ranges)
        {
            nlohmann::json each = {{"from", range.from}, {"color", std::format("#{:06x}", range.color)}, {"on", range.on}};
            if (range.to != std::numeric_limits<double>::infinity())
                each["to"] = range.to;
            section["ranges"].push_back(std::move(each));
        }
        return section;
    }

    void load(le::ext::ExtensionContext &ctx, const nlohmann::json &section, int)
    {
        grx::MapSettings map = grx::map_settings(ctx);
        if (const auto opacity = section.find("opacity"); opacity != section.end() && opacity->is_number())
            map.opacity = opacity->get<double>();
        if (const auto found = section.find("shown"); found != section.end())
            for (const auto &[shown, name] : kShown)
                if (*found == name)
                    map.shown = shown;
        if (const auto ranges = section.find("ranges"); ranges != section.end() && ranges->is_array())
        {
            map.ranges.clear();
            for (const nlohmann::json &each : *ranges)
            {
                if (!each.is_object())
                    return;
                const auto from = each.find("from"), to = each.find("to"), color = each.find("color"), on = each.find("on");
                if (from == each.end() || !from->is_number() || color == each.end() || !color->is_string() || color->get<std::string>().size() != 7)
                    return;
                map.ranges.push_back({.from = from->get<double>(),
                                      .to = to != each.end() && to->is_number() ? to->get<double>() : std::numeric_limits<double>::infinity(),
                                      .color = std::uint32_t(std::strtoul(color->get<std::string>().c_str() + 1, nullptr, 16)),
                                      .on = on == each.end() || !on->is_boolean() || on->get<bool>()});
            }
        }
        // Settings that don't hold together are left as they were.
        (void)grx::set_map_settings(ctx, std::move(map));
    }
}

void le_ext_grx_register(le::ext::Registry &registry)
{
    registry.add_overlay(grx::draw_map);
    registry.add_settings({.version = 1, .save = save, .load = load});
}
