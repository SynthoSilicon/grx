#pragma once
// The congestion map: how full each grid cell is, as a color over the layout,
// and the ranges those colors stand for.

#include "grx/route.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace grx
{
    /// @brief Cells that are as full as this get one color. Percentages of the
    /// open tracks: above `from`, up to and including `to`, so a range from 100
    /// holds just the overfull cells. One from 0 holds empty cells too.
    struct Range
    {
        double from = 0.0;
        double to = 0.0;         // infinity for no end
        std::uint32_t color = 0; // 0xRRGGBB
        bool on = true;

        bool holds(float percent) const { return (percent > from || (from == 0.0 && percent == 0.0f)) && percent <= to; }
        friend bool operator==(const Range &, const Range &) = default;
    };

    /// @brief The most ranges a map can have.
    inline constexpr std::size_t kMostRanges = 32;

    std::vector<Range> default_ranges();
    /// @brief An error unless each range ends above its start and the next one
    /// starts there or later, and there are no more than kMostRanges. What is
    /// between two ranges has no color.
    std::expected<void, std::string> check_ranges(std::span<const Range> ranges);

    /// @brief Edits of one range that keep the rest in order. An end that
    /// touches the next range moves that one's start with it, and the same the
    /// other way; past the other end of either is an error.
    std::expected<void, std::string> move_start(std::vector<Range> &ranges, std::size_t index, double from);
    std::expected<void, std::string> move_end(std::vector<Range> &ranges, std::size_t index, double to);
    /// @brief Makes two of a range: halves, or 20 wide and the rest if it has
    /// no end.
    void split_range(std::vector<Range> &ranges, std::size_t index);

    struct MapSettings
    {
        bool on = false;
        /// @brief The layers to leave out, by name: a cell's color is that of
        /// the fullest of the others. A layer that is new in the next routing
        /// is therefore shown.
        std::vector<std::string> hidden;
        std::vector<Range> ranges = default_ranges();
        double opacity = 0.6; // 0 to 1

        friend bool operator==(const MapSettings &, const MapSettings &) = default;
    };

    /// @brief How full each cell is, in percent of the open tracks of its
    /// fullest layer that isn't hidden: by row, then column. Infinity where
    /// wires are in a cell with nothing open, and -1 where there is nothing at
    /// all.
    std::vector<float> percent_used(const Congestion &congestion, std::span<const std::string> hidden = {});

    /// @brief An error for ranges that check_ranges refuses, or an opacity
    /// outside 0 to 1.
    std::expected<void, std::string> check_map_settings(const MapSettings &settings);

    MapSettings map_settings(const le::ext::ExtensionContext &ctx);
    /// @brief Changes the map and redraws it, if check_map_settings lets it.
    std::expected<void, std::string> set_map_settings(le::ext::ExtensionContext &ctx, MapSettings settings);
    /// @brief How many cells of the last routing are in each range, switched
    /// off or not. Empty without a routing.
    std::vector<std::size_t> cells_in_ranges(const le::ext::ExtensionContext &ctx, const le::ext::ReadView &view);
}
