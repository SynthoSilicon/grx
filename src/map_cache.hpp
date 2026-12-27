#pragma once
// What the congestion map keeps, so that neither a mouse move nor a change of
// color goes through all the cells of a large die again.

#include "grx/map.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace grx
{
    /// Part of the map, in pixels of 2^level by 2^level cells. One column and
    /// row more than the grid has are the same as the last ones, which can be
    /// wider than the others.
    struct MapPart
    {
        std::uint32_t level = 0;
        std::uint32_t column = 0, row = 0; // the first ones
        std::uint32_t columns = 0, rows = 0;

        friend bool operator==(const MapPart &, const MapPart &) = default;
    };

    struct MapImage
    {
        MapPart part;
        std::vector<std::uint32_t> pixels; // premultiplied 0xAARRGGBB, the lowest row first
    };

    /// Each value is worked out again when anything it depends on is another
    /// than when it was saved: the routing (the results are never changed, and
    /// one is held here so that no other can have its address), and the
    /// settings that its key lists. They build on each other, and only the last
    /// one, of the pixels on show, depends on colors.
    class MapCache
    {
    public:
        const std::vector<float> &percent(const std::shared_ptr<const Result> &result, const MapSettings &settings);
        const std::vector<std::size_t> &counts(const std::shared_ptr<const Result> &result, const MapSettings &settings);
        std::shared_ptr<const MapImage> image(const std::shared_ptr<const Result> &result, const MapSettings &settings, const MapPart &part);

    private:
        // Which ranges the cells of each pixel are in, a bit for each.
        struct Level
        {
            std::uint32_t columns = 0, rows = 0;
            std::vector<std::uint32_t> ranges;
        };
        struct PercentKey
        {
            std::shared_ptr<const Result> result;
            std::vector<std::string> hidden;
            bool operator==(const PercentKey &) const = default;
        };
        struct LevelsKey
        {
            PercentKey percent;
            std::vector<std::pair<double, double>> ranges; // from, to
            bool operator==(const LevelsKey &) const = default;
        };
        // By the bits' count: the color of a pixel whose fullest range that is
        // on is that one, and none for 0.
        using Colors = std::array<std::uint32_t, kMostRanges + 1>;
        struct ImageKey
        {
            LevelsKey levels;
            Colors colors{};
            std::uint32_t on = 0; // a bit for each range
            MapPart part;
            bool operator==(const ImageKey &) const = default;
        };

        void sort_into_ranges(const std::shared_ptr<const Result> &result, const MapSettings &settings);

        PercentKey percent_key_;
        std::vector<float> percent_;
        LevelsKey levels_key_;
        std::vector<Level> levels_;
        std::vector<std::size_t> counts_;
        ImageKey image_key_;
        std::shared_ptr<const MapImage> image_;
    };
}
