#pragma once
// The routing grid, and how many tracks are open in each of its cells.

#include "grx/layers.hpp"
#include "grx/placed_pins.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace grx
{
    /// @brief Square cells over the die. The last column and row take what is
    /// left over, so they are between half as wide and half as wide again.
    struct Grid
    {
        le::Rect die{};
        std::int64_t cell = 0; // each side, in database units
        std::uint32_t columns = 0, rows = 0;

        Grid() = default;
        Grid(const le::Rect &die, std::int64_t cell);

        /// @brief The column or row a place is in: the nearest one if it's off
        /// the die.
        std::uint32_t column(std::int64_t x) const { return find(x - die.ll.x, columns); }
        std::uint32_t row(std::int64_t y) const { return find(y - die.ll.y, rows); }
        le::Rect box(std::uint32_t column, std::uint32_t row) const;
        le::Point middle(std::uint32_t column, std::uint32_t row) const;

        friend bool operator==(const Grid &, const Grid &) = default;

    private:
        std::uint32_t find(std::int64_t at, std::uint32_t count) const;
    };

    /// @brief The places of a layer's tracks across the die, lowest first: the
    /// Layout's own (DEF TRACKS) or, without any, the LEF's.
    std::vector<std::int64_t> track_places(const le::Root &root, le::LayoutId layout, const RoutingLayer &layer, const Grid &grid);

    /// @brief The tracks open to wires in each cell: by layer of `range`, then
    /// row, then column. A track counts for the longest part of the cell that
    /// it runs through with nothing in the way: special wiring, blockages, the
    /// pins and obstructions of placed cells, and the wiring of the Routes that
    /// `keeps` is true for.
    std::vector<float> open_tracks(const le::ext::ReadView &view, const PlacedPins &pins, le::LayoutId top, const std::vector<RoutingLayer> &layers,
                                   LayerRange range, const Grid &grid, const std::function<bool(le::RouteId)> &keeps = {});

    namespace detail
    {
        /// @brief Rects that cover a polygon: exactly one with straight edges
        /// along x and y, and a little more than any other.
        std::vector<le::Rect> cover(std::span<const le::Point> polygon);
    }
}
