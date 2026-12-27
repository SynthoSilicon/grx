#pragma once
// The router itself: nets as terminals in grid cells, layers with so many
// tracks in each cell, and the routes that keep within them. It knows nothing
// of sessions or databases.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <vector>

namespace grx
{
    /// @brief Where a net has pins in one grid cell, and the layers that a
    /// route has to join there: `low` to `high`.
    struct GridTerminal
    {
        std::uint16_t x = 0, y = 0;
        std::uint8_t low = 0, high = 0;

        friend auto operator<=>(const GridTerminal &, const GridTerminal &) = default;
    };

    /// @brief How many tracks a net's wires take on each layer: 1, or more for
    /// a wide or shielded net.
    using Tracks = std::vector<float>;

    struct GridNet
    {
        /// @brief Its terminals: `terminal_count` of Problem::terminals, no two
        /// in the same cell.
        std::uint32_t first_terminal = 0, terminal_count = 0;
        /// @brief The layers its wires may be on, both included.
        std::uint8_t lowest = 0, highest = 0;
        /// @brief Which of Problem::tracks it takes.
        std::uint16_t tracks = 0;
    };

    struct Problem
    {
        std::uint32_t columns = 0, rows = 0;
        struct Layer
        {
            bool horizontal = false;
            /// @brief The share of a track that a via takes up in its cell.
            float via = 0.0f;
        };
        std::vector<Layer> layers;
        /// @brief The tracks open to wires, and those in use whatever the
        /// routes are: by layer, then row, then column.
        std::vector<float> open, taken;
        std::vector<Tracks> tracks;
        std::vector<GridTerminal> terminals;
        std::vector<GridNet> nets;

        std::size_t cells() const { return std::size_t(columns) * rows; }
        std::size_t at(std::size_t layer, std::size_t x, std::size_t y) const { return layer * cells() + y * columns + x; }
    };

    /// @brief A straight wire between the middles of two cells of a row or a
    /// column, or a via between two layers in one cell. The first end is the
    /// lower one.
    struct Piece
    {
        std::uint16_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        std::uint8_t layer1 = 0, layer2 = 0;

        bool via() const { return layer1 != layer2; }
        std::uint32_t cells() const { return std::uint32_t(x2 - x1) + std::uint32_t(y2 - y1); }
        friend auto operator<=>(const Piece &, const Piece &) = default;
    };

    /// @brief A net's route: a tree of wires, each as long as it is straight,
    /// and vias. Empty for a net with one terminal.
    using GridRoute = std::vector<Piece>;

    struct Settings
    {
        /// @brief The most times that nets in overfull cells are routed again.
        int rounds = 30;
        /// @brief What a via costs, as a share of a wire through one cell.
        float via_cost = 0.35f;
        /// @brief How much more a wire costs in a cell as its tracks fill up:
        /// this share of a wire more when all are in use. It spreads wires over
        /// the layers, and with 0 they stay on the lowest until those are full.
        float balance = 0.75f;
    };

    struct Round
    {
        std::size_t nets = 0;           // routed in it
        std::size_t overfull_cells = 0; // after it, each layer by itself
        double overflow = 0.0;          // the tracks missing there
    };

    struct Solution
    {
        std::vector<GridRoute> routes; // by net
        /// @brief The tracks in use, as Problem::open: by the routes and what
        /// was taken before them.
        std::vector<float> used;
        /// @brief The first is every net's first route.
        std::vector<Round> rounds;
        /// @brief The round whose routes these are.
        std::size_t best_round = 0;
    };

    /// @brief Routes every net. The same problem gives the same routes with
    /// any number of threads. An error if a net's layers can't join its
    /// terminals; overfull cells aren't one. `progress`, if any, hears of each
    /// round as it ends.
    std::expected<Solution, std::string> solve(const Problem &problem, const Settings &settings = {},
                                               const std::function<void(const Round &)> &progress = {});

    /// @brief By how many tracks a cell is overfull.
    float overflow_of(float open, float used);

    namespace detail
    {
        /// @brief Makes `route` one tree that joins the terminals: pieces that
        /// lie on each other are merged, and loops and ends that lead nowhere
        /// are removed.
        void tidy(GridRoute &route, const GridTerminal *terminals, std::size_t terminal_count);
    }
}
