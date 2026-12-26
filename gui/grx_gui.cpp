// grx's GUI: the Congestion window, and a toolbar button for the map. The map
// isn't part of the design, so changes to it go straight to grx's settings and
// not through Tcl.

#include "grx/icons.hpp" // generated from gui/icons.svg
#include "grx/map.hpp"
#include "../src/state.hpp"

#include <le/extension_gui.hpp>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    // What the window keeps between frames. Only the GUI thread uses it.
    struct WindowState
    {
        // As of the last frame that could read the database.
        std::shared_ptr<const grx::Result> result;
        std::vector<std::size_t> counts;
        bool edited = false;
        bool other_layout = false;
        std::string error; // why the last change to a range was refused
    };

    const ImVec4 kWarning(0.95f, 0.65f, 0.2f, 1.0f);

    std::string percent_text(double value) { return std::isfinite(value) ? std::format("{:g}", value) : std::string("no end"); }

    // A number that changes once Enter is pressed or the field is left, and
    // "no end" when there is none.
    bool percent_field(const char *id, double &value)
    {
        std::string shown = percent_text(value);
        char text[32] = {};
        shown.copy(text, sizeof(text) - 1);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.0f);
        ImGui::InputText(id, text, sizeof(text), ImGuiInputTextFlags_AutoSelectAll);
        if (!ImGui::IsItemDeactivatedAfterEdit() || shown == text)
            return false;
        char *end = nullptr;
        const double typed = std::strtod(text, &end);
        const std::string_view entered = text;
        value = entered.empty() || entered == "no end" ? std::numeric_limits<double>::infinity()
                : *end == '\0'                         ? typed
                                                      : std::numeric_limits<double>::quiet_NaN(); // refused as any other bad value
        return true;
    }

    bool shown_combo(grx::MapSettings &map, const grx::Congestion &congestion)
    {
        static constexpr std::pair<grx::Shown, const char *> kShown[] = {
            {grx::Shown::WORST, "Fullest layer"}, {grx::Shown::HORIZONTAL, "Horizontal layers together"}, {grx::Shown::VERTICAL, "Vertical layers together"}};
        std::string now = map.layer;
        for (const auto &[shown, label] : kShown)
            if (map.shown == shown)
                now = label;
        bool changed = false;
        if (!ImGui::BeginCombo("Show", now.c_str()))
            return false;
        for (const auto &[shown, label] : kShown)
            if (ImGui::Selectable(label, map.shown == shown))
            {
                map.shown = shown;
                changed = true;
            }
        for (const grx::Congestion::Layer &layer : congestion.layers)
            if (ImGui::Selectable(layer.name.c_str(), map.shown == grx::Shown::LAYER && map.layer == layer.name))
            {
                map.shown = grx::Shown::LAYER;
                map.layer = layer.name;
                changed = true;
            }
        ImGui::EndCombo();
        return changed;
    }

    // The ranges, each with its switch, color, start, end and cell count.
    bool range_table(grx::MapSettings &map, WindowState &window)
    {
        bool changed = false;
        if (!ImGui::BeginTable("ranges", 6, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
            return false;
        for (const char *heading : {"On", "Color", "Above %", "Up to %", "Cells", ""})
            ImGui::TableSetupColumn(heading);
        ImGui::TableHeadersRow();
        const auto keep = [&](const std::expected<void, std::string> &done) {
            window.error = done ? "" : done.error();
            changed |= done.has_value();
        };
        std::size_t split = map.ranges.size(), remove = map.ranges.size();
        for (std::size_t i = 0; i < map.ranges.size(); ++i)
        {
            ImGui::PushID(int(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            changed |= ImGui::Checkbox("##on", &map.ranges[i].on);
            ImGui::TableNextColumn();
            const std::uint32_t color = map.ranges[i].color;
            float parts[3] = {float(color >> 16 & 255) / 255.0f, float(color >> 8 & 255) / 255.0f, float(color & 255) / 255.0f};
            if (ImGui::ColorEdit3("##color", parts, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel))
            {
                const auto byte = [](float part) { return std::uint32_t(std::lround(std::clamp(part, 0.0f, 1.0f) * 255.0f)); };
                map.ranges[i].color = byte(parts[0]) << 16 | byte(parts[1]) << 8 | byte(parts[2]);
                changed = true;
            }
            ImGui::TableNextColumn();
            if (double from = map.ranges[i].from; percent_field("##from", from))
                keep(grx::move_start(map.ranges, i, from));
            ImGui::TableNextColumn();
            if (double to = map.ranges[i].to; percent_field("##to", to))
                keep(grx::move_end(map.ranges, i, to));
            ImGui::TableNextColumn();
            if (i < window.counts.size())
                ImGui::Text("%zu", window.counts[i]);
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Split"))
                split = i;
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove"))
                remove = i;
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (split < map.ranges.size())
        {
            grx::split_range(map.ranges, split);
            changed = true;
        }
        else if (remove < map.ranges.size())
        {
            map.ranges.erase(map.ranges.begin() + std::ptrdiff_t(remove));
            changed = true;
        }
        if (ImGui::SmallButton("Reset ranges"))
        {
            map.ranges = grx::default_ranges();
            window.error.clear();
            changed = true;
        }
        return changed;
    }

    std::expected<void, std::string> change_map(le::ext::ExtGuiContext &ctx, grx::MapSettings map)
    {
        if (const auto good = grx::check_map_settings(map); !good)
            return good;
        ctx.with_data<grx::State>([&](grx::State &state) { state.map = std::move(map); });
        ctx.request_redraw();
        return {};
    }

    void toggle_map(le::ext::ExtGuiContext &ctx)
    {
        ctx.with_data<grx::State>([](grx::State &state) { state.map.on = !state.map.on; });
        ctx.request_redraw();
    }

    void draw_window(le::ext::ExtGuiContext &ctx)
    {
        WindowState &window = ctx.data<WindowState>();
        if (const le::ext::ReadView view = ctx.read(); view.valid())
        {
            ctx.with_data<grx::State>([&](grx::State &state) {
                const bool same = state.database == view.root().serial();
                window.result = same ? state.result : nullptr;
                window.counts = window.result ? state.map_cache.counts(window.result, state.map) : std::vector<std::size_t>{};
            });
            window.edited = window.result && window.result->mutation_version != view.root().mutation_version();
            window.other_layout = window.result && window.result->congestion.layout != view.current_layout();
        }
        if (!window.result)
        {
            ImGui::TextWrapped("Nothing is routed yet. Route the placed design with grx_route in the console.");
            return;
        }
        const grx::Report &report = window.result->report;
        ImGui::TextWrapped("%s", std::format("{} x {} cells of {:g} um, layers {} to {}", report.columns, report.rows, report.cell_um, report.layers.front().name,
                                             report.layers.back().name)
                                     .c_str());
        if (report.overfull_cells == 0)
            ImGui::TextWrapped("No cell is overfull.");
        else
            ImGui::TextWrapped("%s", std::format("Overfull in {} places, counting each layer, and {:.1f} tracks short in all", report.overfull_cells, report.overflow).c_str());
        if (window.edited)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kWarning);
            ImGui::TextWrapped("The design was edited after this routing. Route it again to bring the map up to date.");
            ImGui::PopStyleColor();
        }
        if (window.other_layout)
            ImGui::TextWrapped("The map is of another layout than the one on show.");
        ImGui::Separator();

        grx::MapSettings map = ctx.with_data<grx::State>([](const grx::State &state) { return state.map; });
        bool changed = ImGui::Checkbox("Show the map", &map.on);
        changed |= shown_combo(map, window.result->congestion);
        if (map.shown == grx::Shown::LAYER && std::ranges::find(window.result->congestion.layers, map.layer, &grx::Congestion::Layer::name) == window.result->congestion.layers.end())
            ImGui::TextWrapped("%s", std::format("The last routing didn't use layer {}, so the map is empty.", map.layer).c_str());
        float opacity = float(map.opacity * 100.0);
        if (ImGui::SliderFloat("Opacity", &opacity, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
        {
            map.opacity = opacity / 100.0;
            changed = true;
        }
        changed |= range_table(map, window);
        if (!window.error.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kWarning);
            ImGui::TextWrapped("%s", window.error.c_str());
            ImGui::PopStyleColor();
        }
        if (changed)
            if (const auto done = change_map(ctx, std::move(map)); !done)
                window.error = done.error();
    }
}

void le_ext_grx_register_gui(le::ext::GuiRegistry &registry)
{
    registry.add_window({.title = "Congestion", .dock = le::ext::Dock::RIGHT, .draw = draw_window});
    registry.add_toolbar_button({.icon = grx::icons::icon(grx::icons::Icon::Congestion), .label = "Congest", .tooltip = "Show or hide the congestion map (grx)", .action = toggle_map});
}
