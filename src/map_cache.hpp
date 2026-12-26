#pragma once
// What the congestion map keeps so that drawing it doesn't start from the
// routes on every mouse move.

#include "grx/map.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace grx
{
    /// The map as pixels, each `step` by `step` cells, the lowest row first.
    /// One column and row more than the grid has, as its last ones can be wider
    /// than the others.
    struct MapImage
    {
        std::uint32_t columns = 0, rows = 0, step = 1;
        std::vector<std::uint32_t> pixels; // premultiplied 0xAARRGGBB
    };

    /// Each value is worked out again when anything it depends on is another
    /// than when it was saved: the routing (the results are never changed, and
    /// one is held here so that no other can have its address), and the
    /// settings that its key lists.
    class MapCache
    {
    public:
        const std::vector<float> &percent(const std::shared_ptr<const Result> &result, const MapSettings &settings);
        const std::vector<std::size_t> &counts(const std::shared_ptr<const Result> &result, const MapSettings &settings);
        std::shared_ptr<const MapImage> image(const std::shared_ptr<const Result> &result, const MapSettings &settings, std::uint32_t step);

    private:
        struct PercentKey
        {
            std::shared_ptr<const Result> result;
            Shown shown = Shown::WORST;
            std::string layer;
            bool operator==(const PercentKey &) const = default;
        };
        struct CountsKey
        {
            PercentKey percent;
            std::vector<Range> ranges;
            bool operator==(const CountsKey &) const = default;
        };
        struct ImageKey
        {
            CountsKey counts;
            double opacity = 0.0;
            std::uint32_t step = 0;
            bool operator==(const ImageKey &) const = default;
        };
        PercentKey percent_key_;
        std::vector<float> percent_;
        CountsKey counts_key_;
        std::vector<std::size_t> counts_;
        ImageKey image_key_;
        std::shared_ptr<const MapImage> image_;
    };
}
