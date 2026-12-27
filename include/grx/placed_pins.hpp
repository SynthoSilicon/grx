#pragma once
// Where a design's leaf pins and top ports are, from its Layout.

#include "grx/layers.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace grx
{
    /// @brief A pin or port of a net: where a wire reaches it.
    struct Terminal
    {
        le::Point at;
        /// @brief Its routing layer, as an index.
        std::uint32_t layer = 0;
    };

    /// @brief Rotates, mirrors and moves a cell's or block's own coordinates
    /// into its parent's.
    struct Transform
    {
        // x' = xx * x + xy * y + dx, y' = yx * x + yy * y + dy
        std::int64_t xx = 1, xy = 0, yx = 0, yy = 1;
        std::int64_t dx = 0, dy = 0;

        le::Point apply(le::Point p) const { return {xx * p.x + xy * p.y + dx, yx * p.x + yy * p.y + dy}; }
        /// @brief Applies `inner`, then this.
        Transform operator*(const Transform &inner) const;

        friend bool operator==(const Transform &, const Transform &) = default;
    };

    /// @brief A cell with the box `box`, in its own coordinates, placed with
    /// the lower left corner of its turned box at `location`.
    Transform place(le::Orientation orientation, const le::Rect &box, le::Point location);

    /// @brief The box of a cell or block in its own coordinates, which a
    /// Placement's location is the lower left corner of: its Abstract's, or its
    /// Layout's die area.
    le::Rect design_box(const le::ext::ReadView &view, le::DesignId design);

    /// @brief The placed pins and ports of one top design, as they are when
    /// this is made.
    class PlacedPins
    {
    public:
        using Index = le::FlatConnectivity::Index;
        static constexpr Index none = le::FlatConnectivity::none;

        PlacedPins(const le::ext::ReadView &view, const le::FlatConnectivity &flat, le::LayoutId layout, const std::vector<RoutingLayer> &layers);

        /// @brief Whether a leaf's cell has a place in the Layout.
        bool placed(const le::Root &root, Index leaf) const;
        /// @brief Where a leaf's pin is, or nullopt if the cell isn't placed.
        /// A pin with no shapes is at the middle of its cell; `shapeless`
        /// says so.
        std::optional<Terminal> pin(const le::Root &root, const le::FlatConnectivity &flat, Index pin, bool &shapeless) const;
        /// @brief Where a top port is, or nullopt if it has no place.
        std::optional<Terminal> port(Index port) const { return ports_[port]; }

        /// @brief The top Layout and each placed block's own, with where it is.
        std::vector<std::pair<le::LayoutId, Transform>> layouts() const;
        /// @brief The box of the top Layout's die area, if it has one.
        std::optional<le::Rect> die(const le::ext::ReadView &view) const;

    private:
        // A cell: its box and its pins, in its own coordinates.
        struct Cell
        {
            le::Rect box{};
            std::unordered_map<std::string, Terminal> pins;
        };
        // What the leaves of one hierarchical occurrence are placed in: the
        // top Layout, or a placed block's own.
        struct Frame
        {
            le::LayoutId layout;
            Transform transform;
            /// @brief The occurrence whose Layout it is.
            Index block = 0;
        };

        // Which of an Instance's Placements is the one at `hier`: whose name is
        // the path to it, else the oldest. Where the Instance occurs more than
        // once, only the name tells.
        le::PlacementId find_placement(const le::ext::ReadView &view, const le::FlatConnectivity &flat, Index hier, le::InstanceId instance) const;
        // The Instance a Placement in the Layout of `block` names, as an
        // occurrence in the top; an invalid one if its name isn't such a path.
        le::OccurrenceOf<le::InstanceId> named(const le::ext::ReadView &view, const le::FlatConnectivity &flat, Index block,
                                               const le::PlacementData &placement) const;
        // The leaves named by the Placement of an Instance that occurs more
        // than once: one for each place its Layout has.
        std::vector<Index> named_leaves(const le::ext::ReadView &view, const le::FlatConnectivity &flat, const le::PlacementData &placement) const;
        bool occurs_once(le::SchematicId schematic) const;
        void read_ports(const le::ext::ReadView &view, const le::FlatConnectivity &flat);
        void set_placement(const le::ext::ReadView &view, Index leaf, le::PlacementId placement);
        // Reads a cell's pins, once. pin() may run on several threads, so a
        // leaf's cell is read when its Placement is found.
        void add_cell(const le::ext::ReadView &view, le::DesignId design);
        std::optional<Terminal> terminal(const le::ext::ReadView &view, const std::vector<le::ShapeId> &shapes) const;

        le::LayoutId layout_;
        std::unordered_map<le::LayerId, std::uint32_t> layers_;
        std::unordered_map<le::DesignId, Cell> cells_;
        std::vector<Frame> frames_; // by hierarchical occurrence
        std::unordered_map<le::LayoutId, std::vector<Index>> layout_blocks_; // the Frame::block of each
        std::unordered_map<le::SchematicId, std::vector<Index>> schematic_hiers_;
        std::vector<le::PlacementId> leaf_placements_;
        std::vector<std::optional<Terminal>> ports_;
    };
}
