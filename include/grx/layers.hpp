#pragma once
// The routing layers, and how far apart their wires must be.

#include <le/extension.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace grx
{
    struct RoutingLayer
    {
        le::LayerId id;
        std::string name;
        le::RoutingDirection direction = le::RoutingDirection::NONE;
        /// @brief Across its wires, in database units; 0 where the LEF has none.
        std::int64_t width = 0, pitch = 0;
        /// @brief Where the first track is, from the origin.
        std::int64_t offset = 0;

        struct Space
        {
            std::int64_t least_width = 0;  // of the wider shape, up to
            std::int64_t most_width = 0;   // this one
            std::int64_t least_length = 0; // that the two run side by side
            std::int64_t space = 0;
        };
        /// @brief All that apply, by the LEF's SPACINGTABLE or else SPACING.
        std::vector<Space> spaces;

        bool horizontal() const { return direction == le::RoutingDirection::H; }
        /// @brief The space a shape needs that is `width` wide and runs beside
        /// a wire for `length`.
        std::int64_t space(std::int64_t width, std::int64_t length) const;
    };

    /// @brief The technology's routing layers, the lowest first.
    std::vector<RoutingLayer> routing_layers(const le::Root &root, le::TechnologyId technology);

    /// @brief Layers `lowest` to `highest`, as indices.
    struct LayerRange
    {
        std::uint32_t lowest = 0, highest = 0;
        friend bool operator==(const LayerRange &, const LayerRange &) = default;
    };

    /// @brief The range two names give, each of which must be a layer that
    /// wires can be on: with a direction, a width and a pitch, as must all
    /// between them. They need both directions.
    std::expected<LayerRange, std::string> layer_range(const std::vector<RoutingLayer> &layers, const std::string &lowest, const std::string &highest);

    /// @brief What a net's wires need on a layer.
    struct WireNeeds
    {
        std::int64_t width = 0, space = 0;
    };

    /// @brief The tracks a wire takes up on a layer: 1 for one as the layer's
    /// own wires are, and more for a wider one, or one that needs more space.
    float tracks_of(const RoutingLayer &layer, const WireNeeds &needs);
}
