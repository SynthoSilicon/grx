#pragma once
// Routes a placed design, and writes each net's route as a GlobalRoute.

#include "grx/capacity.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace grx
{
    /// @brief The GlobalRoute::source of the routes grx writes.
    inline constexpr const char *kSource = "grx";

    struct Options
    {
        /// @brief The lowest and highest layer for wires, both needed.
        std::string lowest, highest;
        /// @brief A grid cell's side, in tracks of the finest layer routed on.
        double cell_tracks = 15.0;
        /// @brief The same in microns, if above 0, whatever the tracks.
        double cell_um = 0.0;
        /// @brief Nets to leave without a route. Wiring they have already, such
        /// as finished clocks, is in the way of the others.
        std::vector<le::OccurrenceOf<le::NetId>> leave_out;
        /// @brief Goes without the pins that have no place, rather than fail.
        bool allow_unplaced = false;
        /// @brief Takes the place of routes that something else made.
        bool replace = false;
        /// @brief The most times that nets in overfull cells are routed again.
        int rounds = 30;
        /// @brief Called once the routes are found, before they are written and
        /// with the session unlocked. The design may have been edited by then.
        std::function<void()> found;
    };

    /// @brief How full each cell of the grid is, on each layer routed on.
    struct Congestion
    {
        struct Layer
        {
            std::string name;
            bool horizontal = false;
        };
        le::LayoutId layout;
        Grid grid;
        double dbu_per_um = 0.0;
        std::vector<Layer> layers;
        /// @brief Tracks: by layer, then row, then column.
        std::vector<float> open, used;

        std::size_t at(std::size_t layer, std::size_t column, std::size_t row) const { return (layer * grid.rows + row) * grid.columns + column; }
    };

    struct LayerReport
    {
        std::string name;
        double open = 0.0, used = 0.0; // tracks, over all cells
        std::size_t overfull_cells = 0;
        double overflow = 0.0; // tracks missing in those
        double wire_um = 0.0;
        std::size_t vias = 0; // up from it
    };

    struct Report
    {
        std::size_t nets = 0;       // with a route
        std::size_t local_nets = 0; // all in one cell, so without one
        std::size_t left_out = 0;
        std::size_t unplaced_pins = 0;
        std::uint32_t columns = 0, rows = 0;
        double cell_um = 0.0;
        std::vector<LayerReport> layers;
        std::size_t rounds = 0; // of routing again
        double wire_um = 0.0;
        std::size_t vias = 0;
        std::size_t overfull_cells = 0;
        double overflow = 0.0;
    };

    struct Result
    {
        Congestion congestion;
        Report report;
        /// @brief Root::mutation_version() with the routes written: another
        /// one means the design was edited since, or the routes undone.
        std::uint64_t mutation_version = 0;
    };

    /// @brief Overfull cells that touch, on any layers.
    struct FullArea
    {
        le::Rect box{};
        std::size_t cells = 0;
        double overflow = 0.0;
        std::string worst_layer; // with the most of it
    };
    /// @brief The areas with the most overflow, the worst first.
    std::vector<FullArea> full_areas(const Congestion &congestion, std::size_t most);

    /// @brief Routes the current layout, or the only one: every net but supplies
    /// and those left out. Its earlier routes are replaced, in one undo step.
    /// Overfull cells aren't an error; what can't be routed is, and then
    /// nothing changes.
    std::expected<Report, std::string> route(le::ext::ExtensionContext &ctx, const Options &options);

    /// @brief Removes the routes grx made for the current layout, and its
    /// congestion; says how many.
    std::expected<std::size_t, std::string> clear(le::ext::ExtensionContext &ctx);

    /// @brief What the last route() left; null if there was none for this
    /// database, or clear() came after it for the same layout.
    std::shared_ptr<const Result> last_result(const le::ext::ExtensionContext &ctx, const le::ext::ReadView &view);
}
