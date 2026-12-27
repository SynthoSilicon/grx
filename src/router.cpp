#include "grx/router.hpp"

#include "grx/steiner.hpp"
#include "parallel.hpp"

#include <oneapi/tbb/enumerable_thread_specific.h>
#include <oneapi/tbb/parallel_for_each.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <limits>
#include <numeric>
#include <queue>
#include <span>
#include <utility>

namespace grx
{
    namespace
    {
        constexpr float kFar = std::numeric_limits<float>::infinity();
        constexpr std::size_t kMostLayers = 32;
        // Tracks in use are counted in whole parts of a track, so that taking
        // a route out leaves exactly what was there before it.
        constexpr float kParts = 1024.0f;
        // Less than this is not an overflow: a cell's tracks are an estimate.
        constexpr float kTolerance = 0.01f;
        // Nets that are routed at the same time are in different squares of
        // this many cells.
        constexpr std::uint32_t kSquare = 8;

        using PerLayer = std::array<float, kMostLayers>;

        std::int32_t parts(float tracks) { return std::int32_t(std::lround(tracks * kParts)); }

        struct Box
        {
            std::uint32_t x1, y1, x2, y2; // all included
            std::uint32_t half_perimeter() const { return x2 - x1 + y2 - y1; }
            bool holds(std::uint32_t x, std::uint32_t y) const { return x >= x1 && x <= x2 && y >= y1 && y <= y2; }
            Box wider(std::uint32_t margin, const Problem &problem) const
            {
                return {x1 > margin ? x1 - margin : 0, y1 > margin ? y1 - margin : 0, std::min(x2 + margin, problem.columns - 1), std::min(y2 + margin, problem.rows - 1)};
            }
        };

        // The grid's tracks in use, and what a wire or via costs in each cell.
        class Usage
        {
        public:
            Usage(const Problem &problem, const Settings &settings)
                : problem_(problem), balance_(settings.balance), used_(problem.open.size()), history_(problem.open.size()), cost_(problem.open.size())
            {
                for (std::size_t i = 0; i < used_.size(); ++i)
                    used_[i] = parts(problem.taken.empty() ? 0.0f : problem.taken[i]);
                for (const Tracks &tracks : problem.tracks)
                {
                    std::vector<std::int32_t> half;
                    for (const float track : tracks)
                        half.push_back(parts(track / 2.0f));
                    half_wire_.push_back(std::move(half));
                    half.clear();
                    for (std::size_t layer = 0; layer < problem.layers.size(); ++layer)
                        half.push_back(parts(tracks[layer] * problem.layers[layer].via / 2.0f));
                    half_via_.push_back(std::move(half));
                }
                refresh();
            }

            float cost(std::size_t cell) const { return cost_[cell]; }
            float used(std::size_t cell) const { return float(used_[cell]) / kParts; }
            float overflow(std::size_t cell) const { return overflow_of(problem_.open[cell], used(cell)); }

            /// Adds a route, or with `sign` -1 takes it out again.
            void count(const GridRoute &route, std::size_t tracks, int sign)
            {
                for (const Piece &piece : route)
                    for_cells(piece, [&](std::size_t cell, std::size_t layer, int halves) {
                        used_[cell] += sign * halves * (piece.via() ? half_via_ : half_wire_)[tracks][layer];
                        cost_[cell] = work_out(cell);
                    });
            }

            bool overfull(const GridRoute &route) const
            {
                bool found = false;
                for (const Piece &piece : route)
                    for_cells(piece, [&](std::size_t cell, std::size_t, int) { found |= overflow(cell) > 0.0f; });
                return found;
            }

            /// Calls each(x, y) for the overfull cells of a route.
            void for_overfull(const GridRoute &route, const auto &each) const
            {
                for (const Piece &piece : route)
                    for_cells(piece, [&](std::size_t cell, std::size_t, int) {
                        if (overflow(cell) > 0.0f)
                            each(std::uint32_t(cell % problem_.cells() % problem_.columns), std::uint32_t(cell % problem_.cells() / problem_.columns));
                    });
            }

            /// Makes overfull cells cost more from now on.
            void next_round()
            {
                in_parallel(used_.size(), 4096, [&](std::size_t cell) {
                    if (const float over = overflow(cell); over > 0.0f)
                        history_[cell] += std::min(1.0f + over, 4.0f);
                });
                weight_ = std::min(weight_ * 1.25f, 64.0f);
                refresh();
            }

        private:
            // Calls each(cell, layer, halves) for the cells a piece is in: a
            // wire takes half a track of those it ends in.
            void for_cells(const Piece &piece, const auto &each) const
            {
                if (piece.via())
                {
                    for (std::size_t layer = piece.layer1; layer <= piece.layer2; ++layer)
                        each(problem_.at(layer, piece.x1, piece.y1), layer, layer == piece.layer1 || layer == piece.layer2 ? 1 : 2);
                    return;
                }
                const std::size_t first = problem_.at(piece.layer1, piece.x1, piece.y1), last = problem_.at(piece.layer1, piece.x2, piece.y2);
                const std::size_t step = piece.x1 != piece.x2 ? 1 : problem_.columns;
                for (std::size_t cell = first; cell <= last; cell += step)
                    each(cell, piece.layer1, cell == first || cell == last ? 1 : 2);
            }

            // The cost of one more track: 1 in an empty cell, rising slowly
            // as the cell fills up and steadily once it's full.
            float work_out(std::size_t cell) const
            {
                const float open = problem_.open[cell];
                const float over = used(cell) + 1.0f - open;
                const float full = over > 12.0f ? over : over < -12.0f ? 0.0f : std::log1p(std::exp(over));
                // A blocked cell isn't somewhere to go through at any stage.
                const float share = std::min(used(cell) / std::max(open, 1.0f), 1.0f);
                return 1.0f + balance_ * share + history_[cell] + weight_ * full + (open < 0.5f ? 30.0f : 0.0f);
            }

            void refresh()
            {
                in_parallel(cost_.size(), 4096, [&](std::size_t cell) { cost_[cell] = work_out(cell); });
            }

            const Problem &problem_;
            float balance_;
            std::vector<std::int32_t> used_;
            std::vector<float> history_, cost_;
            std::vector<std::vector<std::int32_t>> half_wire_, half_via_; // by Problem::tracks and layer
            float weight_ = 3.0f;
        };

        // One net's first route: its tree's edges as wires with few bends,
        // with the layers of all of them chosen together, from the leaves of
        // the tree up.
        class PatternRouter
        {
        public:
            PatternRouter(const Problem &problem, const Settings &settings, const Usage &usage) : problem_(problem), settings_(settings), usage_(usage) {}

            GridRoute route(const GridNet &net, const Tree &tree)
            {
                net_ = &net;
                tree_ = &tree;
                const std::size_t count = tree.points.size();
                nodes_.assign(count, {});
                for (const auto &[a, b] : tree.edges)
                {
                    nodes_[a].near.push_back(b);
                    nodes_[b].near.push_back(a);
                }
                // Parents before children.
                order_.assign(1, 0);
                for (std::size_t i = 0; i < order_.size(); ++i)
                    for (const std::uint32_t child : nodes_[order_[i]].near)
                        if (child != nodes_[order_[i]].parent)
                        {
                            nodes_[child].parent = order_[i];
                            order_.push_back(child);
                        }
                for (std::size_t i = count; i-- > 0;)
                {
                    join(order_[i]);
                    if (i > 0)
                        connect(order_[i]);
                }

                GridRoute found;
                const PerLayer &top = nodes_[0].cost;
                nodes_[0].layer = std::uint8_t(std::min_element(top.begin() + net.lowest, top.begin() + net.highest + 1) - top.begin());
                for (const std::uint32_t at : order_)
                    trace(at, found);
                return found;
            }

        private:
            struct Way
            {
                enum Kind : std::uint8_t
                {
                    STRAIGHT, // or one bend: along to the parent's column or row, then across
                    TWO_BENDS
                };
                bool across_first = false; // starts along x
                std::uint16_t middle = 0;  // of two bends: the column or row of the part between them
                Kind kind = STRAIGHT;
                std::uint8_t first = 0, second = 0; // the layers of the first two parts
            };
            struct Node
            {
                std::vector<std::uint32_t> near;
                std::uint32_t parent = std::numeric_limits<std::uint32_t>::max();
                std::uint8_t layer = 0; // that it's left on towards the parent
                PerLayer cost;          // of it and all below it, left on each layer
                std::array<std::pair<std::uint8_t, std::uint8_t>, kMostLayers> stack; // the layers its via then joins
                PerLayer arriving;                                                     // the same, at the parent's end of the edge
                std::array<Way, kMostLayers> way;
            };

            std::pair<std::uint32_t, std::uint32_t> cell(std::uint32_t node) const
            {
                return {std::uint32_t(tree_->points[node].x), std::uint32_t(tree_->points[node].y)};
            }
            float tracks(std::size_t layer) const { return problem_.tracks[net_->tracks][layer]; }

            // The cost of vias from the net's lowest layer up to each.
            PerLayer via_costs(std::uint32_t x, std::uint32_t y) const
            {
                PerLayer up;
                up[net_->lowest] = 0.0f;
                for (std::size_t layer = net_->lowest; layer < net_->highest; ++layer)
                    up[layer + 1] = up[layer] + settings_.via_cost * 0.5f * (usage_.cost(problem_.at(layer, x, y)) + usage_.cost(problem_.at(layer + 1, x, y)));
                return up;
            }

            // A wire on `layer` between two cells of a row (or column) `line`.
            float run(std::size_t layer, std::uint32_t line, std::uint32_t from, std::uint32_t to) const
            {
                if (from == to)
                    return 0.0f;
                if (from > to)
                    std::swap(from, to);
                const bool across = problem_.layers[layer].horizontal;
                const std::size_t step = across ? 1 : problem_.columns;
                std::size_t at = across ? problem_.at(layer, from, line) : problem_.at(layer, line, from);
                float sum = -0.5f * usage_.cost(at);
                for (std::uint32_t i = from; i <= to; ++i, at += step)
                    sum += usage_.cost(at);
                sum -= 0.5f * usage_.cost(at - step);
                return sum * tracks(layer);
            }

            // What's below a node costs, for each layer it can be left on: its
            // children arrive on any layer, and one stack of vias joins them,
            // its own pins and that layer.
            void join(std::uint32_t at)
            {
                Node &node = nodes_[at];
                node.cost.fill(kFar);
                const auto [x, y] = cell(at);
                const PerLayer up = via_costs(x, y);
                const GridTerminal *terminal = at < net_->terminal_count ? &problem_.terminals[net_->first_terminal + at] : nullptr;
                std::vector<float> &best = best_; // of each child, over the layers so far
                for (std::uint8_t low = net_->lowest; low <= net_->highest; ++low)
                {
                    best.assign(node.near.size(), kFar);
                    for (std::uint8_t high = low; high <= net_->highest; ++high)
                    {
                        float sum = up[high] - up[low];
                        for (std::size_t i = 0; i < node.near.size(); ++i)
                            if (node.near[i] != node.parent)
                            {
                                best[i] = std::min(best[i], nodes_[node.near[i]].arriving[high]);
                                sum += best[i];
                            }
                        if (terminal && (terminal->low < low || terminal->high > high))
                            continue;
                        for (std::uint8_t layer = low; layer <= high; ++layer)
                            if (sum < node.cost[layer])
                            {
                                node.cost[layer] = sum;
                                node.stack[layer] = {low, high};
                            }
                    }
                }
            }

            // The least that reaching each layer costs by vias at a bend, from
            // costs on layers that run the other way, and from which one.
            void bend(std::uint32_t x, std::uint32_t y, const PerLayer &from, PerLayer &to, std::array<std::uint8_t, kMostLayers> &source) const
            {
                const PerLayer up = via_costs(x, y);
                to = from;
                for (std::uint8_t layer = net_->lowest; layer <= net_->highest; ++layer)
                    source[layer] = layer;
                for (std::uint8_t layer = net_->lowest + 1; layer <= net_->highest; ++layer)
                    if (const float cost = to[layer - 1] + up[layer] - up[layer - 1]; cost < to[layer])
                        to[layer] = cost, source[layer] = source[layer - 1];
                for (std::uint8_t layer = net_->highest; layer > net_->lowest; --layer)
                    if (const float cost = to[layer] + up[layer] - up[layer - 1]; cost < to[layer - 1])
                        to[layer - 1] = cost, source[layer - 1] = source[layer];
            }

            // Adds a wire to costs, on the layers that run its way; the others
            // are then out of reach.
            PerLayer along(const PerLayer &from, bool across, std::uint32_t line, std::uint32_t start, std::uint32_t end) const
            {
                PerLayer to;
                to.fill(kFar);
                for (std::size_t layer = net_->lowest; layer <= net_->highest; ++layer)
                    if (problem_.layers[layer].horizontal == across && from[layer] < kFar)
                        to[layer] = from[layer] + run(layer, line, start, end);
                return to;
            }

            // The ways from a node to its parent.
            void connect(std::uint32_t at)
            {
                Node &node = nodes_[at];
                node.arriving.fill(kFar);
                const auto [x1, y1] = cell(at);
                const auto [x2, y2] = cell(node.parent);
                const auto keep = [&](const PerLayer &cost, const auto &way_to) {
                    for (std::uint8_t layer = net_->lowest; layer <= net_->highest; ++layer)
                        if (cost[layer] < node.arriving[layer])
                        {
                            node.arriving[layer] = cost[layer];
                            node.way[layer] = way_to(layer);
                        }
                };
                std::array<std::uint8_t, kMostLayers> first, second;
                PerLayer turned;
                for (const bool across : {true, false})
                {
                    // Along `a` first; `b` is the other coordinate.
                    const auto [a1, b1, a2, b2] = across ? std::array{x1, y1, x2, y2} : std::array{y1, x1, y2, x2};
                    if (a1 == a2)
                        continue;
                    const PerLayer straight = along(node.cost, across, b1, a1, a2);
                    if (b1 == b2)
                    {
                        keep(straight, [&](std::uint8_t layer) { return Way{.across_first = across, .first = layer, .second = layer}; });
                        continue;
                    }
                    bend(across ? a2 : b1, across ? b1 : a2, straight, turned, first);
                    keep(along(turned, !across, a2, b1, b2),
                         [&](std::uint8_t layer) { return Way{.across_first = across, .first = first[layer], .second = layer}; });
                    // Two bends, with the middle part in a few places between.
                    constexpr std::uint32_t kPlaces = 5;
                    const std::uint32_t low = std::min(a1, a2), length = std::max(a1, a2) - low, places = std::min(kPlaces, length - 1);
                    for (std::uint32_t i = 1; i <= places; ++i)
                    {
                        const std::uint32_t middle = low + length * i / (places + 1);
                        if (middle == low)
                            continue;
                        bend(across ? middle : b1, across ? b1 : middle, along(node.cost, across, b1, a1, middle), turned, first);
                        const PerLayer crossed = along(turned, !across, middle, b1, b2);
                        bend(across ? middle : b2, across ? b2 : middle, crossed, turned, second);
                        keep(along(turned, across, b2, middle, a2), [&](std::uint8_t layer) {
                            return Way{.across_first = across, .middle = std::uint16_t(middle), .kind = Way::TWO_BENDS, .first = first[second[layer]], .second = second[layer]};
                        });
                    }
                }
            }

            // Writes a node's vias and the wires to its children, whose
            // `layer` this decides.
            void trace(std::uint32_t at, GridRoute &route)
            {
                const Node &node = nodes_[at];
                const auto [low, high] = node.stack[node.layer];
                const auto [x, y] = cell(at);
                add(route, x, y, low, x, y, high);
                for (const std::uint32_t child : node.near)
                {
                    if (child == node.parent)
                        continue;
                    Node &below = nodes_[child];
                    std::uint8_t arrives = low;
                    for (std::uint8_t layer = low; layer <= high; ++layer)
                        if (below.arriving[layer] < below.arriving[arrives])
                            arrives = layer;
                    const Way &way = below.way[arrives];
                    below.layer = way.first;
                    const auto [cx, cy] = cell(child);
                    if (way.kind == Way::TWO_BENDS)
                    {
                        const std::uint32_t ax = way.across_first ? way.middle : cx, ay = way.across_first ? cy : way.middle;
                        const std::uint32_t bx = way.across_first ? way.middle : x, by = way.across_first ? y : way.middle;
                        add(route, cx, cy, way.first, ax, ay, way.first);
                        add(route, ax, ay, way.first, ax, ay, way.second);
                        add(route, ax, ay, way.second, bx, by, way.second);
                        add(route, bx, by, way.second, bx, by, arrives);
                        add(route, bx, by, arrives, x, y, arrives);
                    }
                    else
                    {
                        const std::uint32_t ax = way.across_first ? x : cx, ay = way.across_first ? cy : y;
                        add(route, cx, cy, way.first, ax, ay, way.first);
                        add(route, ax, ay, way.first, ax, ay, arrives);
                        add(route, ax, ay, arrives, x, y, arrives);
                    }
                }
            }

            static void add(GridRoute &route, std::uint32_t x1, std::uint32_t y1, std::uint8_t layer1, std::uint32_t x2, std::uint32_t y2, std::uint8_t layer2)
            {
                if (x1 == x2 && y1 == y2 && layer1 == layer2)
                    return;
                const auto small = [](std::uint32_t value) { return std::uint16_t(value); };
                route.push_back({small(std::min(x1, x2)), small(std::min(y1, y2)), small(std::max(x1, x2)), small(std::max(y1, y2)), std::min(layer1, layer2),
                                 std::max(layer1, layer2)});
            }

            const Problem &problem_;
            const Settings &settings_;
            const Usage &usage_;
            const GridNet *net_ = nullptr;
            const Tree *tree_ = nullptr;
            std::vector<Node> nodes_;
            std::vector<std::uint32_t> order_;
            std::vector<float> best_;
        };

        // One of the parts of a net that a search has to join: all places with
        // the same `group` are one part already.
        struct Place
        {
            std::uint32_t group = 0;
            GridTerminal at;
        };

        // Looks for the cheapest way from what is joined of a net to its
        // nearest part that isn't, through any cells of a box, until all are.
        class SearchRouter
        {
        public:
            /// Adds the pieces to `found`. The places are all in the box.
            void join(const Problem &problem, const Settings &settings, const Usage &usage, const GridNet &net, const Box &box, std::span<const Place> places,
                      GridRoute &found)
            {
                box_ = box;
                columns_ = box.x2 - box.x1 + 1;
                rows_ = box.y2 - box.y1 + 1;
                lowest_ = net.lowest;
                layers_ = std::uint32_t(net.highest) - net.lowest + 1;
                const std::size_t count = std::size_t(layers_) * rows_ * columns_;
                if (seen_.size() < count)
                {
                    seen_.resize(count, 0);
                    cost_.resize(count);
                    from_.resize(count);
                    joined_.resize(count, 0);
                    wanted_.resize(count, 0);
                }
                ++net_run_;

                left_.assign(places.begin(), places.end());
                for (const auto &[group, at] : left_)
                    for (std::uint32_t layer = at.low; layer <= at.high; ++layer)
                        wanted_[node(at.x, at.y, layer)] = net_run_;
                tree_.clear();
                take(places.front().group, found);
                const Tracks &tracks = problem.tracks[net.tracks];
                while (!left_.empty())
                    join_nearest(problem, settings, usage, tracks, found);
            }

        private:
            enum Step : std::uint8_t
            {
                START,
                LEFT,
                RIGHT,
                DOWN,
                UP,
                LOWER,
                HIGHER
            };
            struct Entry
            {
                float estimate; // of the whole way
                float cost;     // so far
                std::uint32_t node;
                // By node too, so that the order doesn't depend on the queue.
                bool operator<(const Entry &other) const { return estimate != other.estimate ? estimate > other.estimate : node > other.node; }
            };

            std::uint32_t node(std::uint32_t x, std::uint32_t y, std::uint32_t layer) const
            {
                return ((layer - lowest_) * rows_ + (y - box_.y1)) * columns_ + (x - box_.x1);
            }

            void add_to_tree(std::uint32_t node)
            {
                if (joined_[node] == net_run_)
                    return;
                joined_[node] = net_run_;
                tree_.push_back(node);
            }

            // Joins all places of a group, each with its own layers.
            void take(std::uint32_t group, GridRoute &found)
            {
                for (const Place &place : left_)
                {
                    if (place.group != group)
                        continue;
                    const GridTerminal &at = place.at;
                    for (std::uint32_t layer = at.low; layer <= at.high; ++layer)
                    {
                        const std::uint32_t joined = node(at.x, at.y, layer);
                        wanted_[joined] = 0;
                        add_to_tree(joined);
                    }
                    if (at.low < at.high)
                        found.push_back({at.x, at.y, at.x, at.y, at.low, at.high});
                }
                std::erase_if(left_, [&](const Place &place) { return place.group == group; });
            }

            void join_nearest(const Problem &problem, const Settings &settings, const Usage &usage, const Tracks &tracks, GridRoute &found)
            {
                ++search_;
                // No way is shorter than straight to the box of what is left.
                Box targets{std::numeric_limits<std::uint32_t>::max(), std::numeric_limits<std::uint32_t>::max(), 0, 0};
                for (const auto &[group, at] : left_)
                    targets = {std::min<std::uint32_t>(targets.x1, at.x), std::min<std::uint32_t>(targets.y1, at.y), std::max<std::uint32_t>(targets.x2, at.x),
                               std::max<std::uint32_t>(targets.y2, at.y)};
                const float least = *std::min_element(tracks.begin() + lowest_, tracks.begin() + lowest_ + layers_);
                const auto beyond = [](std::uint32_t at, std::uint32_t low, std::uint32_t high) { return at < low ? low - at : at > high ? at - high : 0; };
                const auto remaining = [&](std::uint32_t x, std::uint32_t y) { return least * float(beyond(x, targets.x1, targets.x2) + beyond(y, targets.y1, targets.y2)); };

                queue_.clear();
                for (const std::uint32_t at : tree_)
                {
                    seen_[at] = search_;
                    cost_[at] = 0.0f;
                    from_[at] = START;
                    queue_.push_back({remaining(box_.x1 + at % columns_, box_.y1 + at / columns_ % rows_), 0.0f, at});
                }
                std::make_heap(queue_.begin(), queue_.end());
                const std::size_t row = problem.columns, layer_cells = problem.cells(), in_layer = std::size_t(rows_) * columns_;
                while (true)
                {
                    std::pop_heap(queue_.begin(), queue_.end());
                    const Entry entry = queue_.back();
                    queue_.pop_back();
                    if (entry.cost > cost_[entry.node])
                        continue;
                    const std::uint32_t x = box_.x1 + entry.node % columns_, y = box_.y1 + entry.node / columns_ % rows_;
                    const std::uint32_t layer = lowest_ + std::uint32_t(entry.node / in_layer);
                    if (wanted_[entry.node] == net_run_)
                        return trace(entry.node, x, y, layer, found);
                    const std::size_t cell = problem.at(layer, x, y);
                    const float here = usage.cost(cell);
                    const auto reach = [&](std::uint32_t to, std::size_t to_cell, float share, std::uint32_t to_x, std::uint32_t to_y, Step step) {
                        const float cost = entry.cost + share * 0.5f * (here + usage.cost(to_cell));
                        if (seen_[to] == search_ && cost_[to] <= cost)
                            return;
                        seen_[to] = search_;
                        cost_[to] = cost;
                        from_[to] = step;
                        queue_.push_back({cost + remaining(to_x, to_y), cost, to});
                        std::push_heap(queue_.begin(), queue_.end());
                    };
                    if (problem.layers[layer].horizontal)
                    {
                        if (x > box_.x1)
                            reach(entry.node - 1, cell - 1, tracks[layer], x - 1, y, LEFT);
                        if (x < box_.x2)
                            reach(entry.node + 1, cell + 1, tracks[layer], x + 1, y, RIGHT);
                    }
                    else
                    {
                        if (y > box_.y1)
                            reach(entry.node - columns_, cell - row, tracks[layer], x, y - 1, DOWN);
                        if (y < box_.y2)
                            reach(entry.node + columns_, cell + row, tracks[layer], x, y + 1, UP);
                    }
                    if (layer > lowest_)
                        reach(entry.node - std::uint32_t(in_layer), cell - layer_cells, settings.via_cost, x, y, LOWER);
                    if (layer + 1 < lowest_ + layers_)
                        reach(entry.node + std::uint32_t(in_layer), cell + layer_cells, settings.via_cost, x, y, HIGHER);
                }
            }

            // Writes the way back from where a group was reached, a piece for
            // each straight part, and joins the group.
            void trace(std::uint32_t at, std::uint32_t x, std::uint32_t y, std::uint32_t layer, GridRoute &found)
            {
                const std::uint32_t group =
                    std::ranges::find_if(left_, [&](const Place &place) { return place.at.x == x && place.at.y == y && place.at.low <= layer && layer <= place.at.high; })->group;
                add_to_tree(at);
                while (from_[at] != START)
                {
                    const Step step = Step(from_[at]);
                    const std::uint32_t end_x = x, end_y = y, end_layer = layer;
                    while (from_[at] == step)
                    {
                        switch (step)
                        {
                        case LEFT: ++x; break;
                        case RIGHT: --x; break;
                        case DOWN: ++y; break;
                        case UP: --y; break;
                        case LOWER: ++layer; break;
                        case HIGHER: --layer; break;
                        case START: break;
                        }
                        at = node(x, y, layer);
                        add_to_tree(at);
                    }
                    const auto small = [](std::uint32_t value) { return std::uint16_t(value); };
                    found.push_back({small(std::min(x, end_x)), small(std::min(y, end_y)), small(std::max(x, end_x)), small(std::max(y, end_y)),
                                     std::uint8_t(std::min(layer, end_layer)), std::uint8_t(std::max(layer, end_layer))});
                }
                take(group, found);
            }

            Box box_{};
            std::uint32_t columns_ = 0, rows_ = 0, lowest_ = 0, layers_ = 0;
            std::uint32_t search_ = 0, net_run_ = 0;
            // By node of the box: which search last reached it, at what cost
            // and by which step; which net's tree or terminals it was last in.
            std::vector<std::uint32_t> seen_, joined_, wanted_;
            std::vector<float> cost_;
            std::vector<std::uint8_t> from_;
            std::vector<std::uint32_t> tree_;
            std::vector<Place> left_;
            std::vector<Entry> queue_;
        };

        // The parts of a net's route that go through overfull cells, taken out and
        // found again. A long net would otherwise search a large part of the
        // die for every place it is overfull in, and keep all others waiting.
        class PartRouter
        {
        public:
            /// Boxes around the overfull cells of a route, up to kWindow cells
            /// each way and `margin` more on each side.
            static std::vector<Box> windows(const Problem &problem, const Usage &usage, const GridRoute &route, std::uint32_t margin)
            {
                std::vector<Box> found;
                usage.for_overfull(route, [&](std::uint32_t x, std::uint32_t y) {
                    for (Box &box : found)
                    {
                        const Box larger{std::min(box.x1, x), std::min(box.y1, y), std::max(box.x2, x), std::max(box.y2, y)};
                        if (larger.x2 - larger.x1 >= kWindow || larger.y2 - larger.y1 >= kWindow)
                            continue;
                        box = larger;
                        return;
                    }
                    found.push_back({x, y, x, y});
                });
                for (Box &box : found)
                    box = box.wider(margin, problem);
                return found;
            }

            /// Routes what is in a window again and changes the usage there. The
            /// route joins the same terminals after it, but may have loops and
            /// ends that lead nowhere.
            void route(const Problem &problem, const Settings &settings, Usage &usage, SearchRouter &search, const GridNet &net, const Box &window, GridRoute &route)
            {
                cut(route, window);
                if (!usage.overfull(inside_))
                    return; // it was before others moved
                find_places(std::span(problem.terminals.data() + net.first_terminal, net.terminal_count), window);
                usage.count(inside_, net.tracks, -1);
                found_.clear();
                if (!places_.empty())
                    search.join(problem, settings, usage, net, window, places_, found_);
                usage.count(found_, net.tracks, 1);
                route = outside_;
                route.insert(route.end(), found_.begin(), found_.end());
            }

        private:
            static constexpr std::uint32_t kWindow = 48;

            // Splits the route where it goes into the window. A piece along the
            // window's edge is inside.
            void cut(const GridRoute &route, const Box &window)
            {
                inside_.clear();
                outside_.clear();
                for (const Piece &piece : route)
                {
                    Piece part = piece;
                    part.x1 = std::uint16_t(std::max<std::uint32_t>(piece.x1, window.x1));
                    part.y1 = std::uint16_t(std::max<std::uint32_t>(piece.y1, window.y1));
                    part.x2 = std::uint16_t(std::min<std::uint32_t>(piece.x2, window.x2));
                    part.y2 = std::uint16_t(std::min<std::uint32_t>(piece.y2, window.y2));
                    if (part.x1 > part.x2 || part.y1 > part.y2 || (!piece.via() && part.cells() == 0))
                    {
                        outside_.push_back(piece);
                        continue;
                    }
                    inside_.push_back(part);
                    if (Piece before = piece; before.x2 = part.x1, before.y2 = part.y1, before.cells() > 0)
                        outside_.push_back(before);
                    if (Piece after = piece; after.x1 = part.x2, after.y1 = part.y2, after.cells() > 0)
                        outside_.push_back(after);
                }
            }

            // Where the window has terminals or the rest of the route comes to
            // its edge. Places that are joined outside it are one group.
            void find_places(std::span<const GridTerminal> terminals, const Box &window)
            {
                // Terminals are joined to the route like pieces of it.
                parts_ = outside_;
                for (const GridTerminal &at : terminals)
                    if (window.holds(at.x, at.y))
                        parts_.push_back({at.x, at.y, at.x, at.y, at.low, at.high});
                // By their left ends, so that each is held just against those
                // that start before it ends: a net can have thousands.
                std::ranges::stable_sort(parts_, {}, &Piece::x1);
                group_.resize(parts_.size());
                std::iota(group_.begin(), group_.end(), 0u);
                const auto first = [&](std::uint32_t part) {
                    while (group_[part] != part)
                        part = group_[part] = group_[group_[part]];
                    return part;
                };
                for (std::uint32_t a = 0; a < parts_.size(); ++a)
                    for (std::uint32_t b = a + 1; b < parts_.size() && parts_[b].x1 <= parts_[a].x2; ++b)
                        if (touch(parts_[a], parts_[b]))
                            if (const std::uint32_t one = first(a), other = first(b); one != other)
                                group_[std::max(one, other)] = std::min(one, other);
                places_.clear();
                for (std::uint32_t i = 0; i < parts_.size(); ++i)
                {
                    const Piece &part = parts_[i];
                    // What is outside has just an end in the window, if anything.
                    if (window.holds(part.x1, part.y1))
                        places_.push_back({first(i), {part.x1, part.y1, part.layer1, part.layer2}});
                    else if (window.holds(part.x2, part.y2))
                        places_.push_back({first(i), {part.x2, part.y2, part.layer1, part.layer2}});
                }
            }

            static bool touch(const Piece &a, const Piece &b)
            {
                return a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2 && a.layer1 <= b.layer2 && b.layer1 <= a.layer2;
            }

            GridRoute inside_, outside_, found_;
            std::vector<Piece> parts_; // a terminal of one layer has no length
            std::vector<std::uint32_t> group_;
            std::vector<Place> places_;
        };

        // Puts nets that touch the same squares of the grid in order, and the
        // others side by side: calls each(net) for a net after all those before
        // it in `nets` that have a box which shares a square with one of its own.
        class Schedule
        {
        public:
            explicit Schedule(const Problem &problem)
                : columns_((problem.columns + kSquare - 1) / kSquare), last_(std::size_t(columns_) * ((problem.rows + kSquare - 1) / kSquare))
            {
            }

            /// `boxes_of` gives a net's boxes.
            void run(std::span<const std::uint32_t> nets, const auto &boxes_of, const auto &each)
            {
                // Each net waits for the last one before it in every square.
                std::ranges::fill(last_, kNone);
                std::vector<std::uint32_t> before(nets.size(), 0), first(nets.size(), kNone);
                std::vector<Waiting> waiting; // a list for each net, from `first`
                for (std::uint32_t i = 0; i < nets.size(); ++i)
                    for (const Box &box : boxes_of(nets[i]))
                        for (std::uint32_t y = box.y1 / kSquare; y <= box.y2 / kSquare; ++y)
                            for (std::uint32_t x = box.x1 / kSquare; x <= box.x2 / kSquare; ++x)
                            {
                                const std::uint32_t last = std::exchange(last_[std::size_t(y) * columns_ + x], i);
                                // Once is enough for squares that share the net before.
                                if (last == kNone || last == i || (first[last] != kNone && waiting[first[last]].net == i))
                                    continue;
                                waiting.push_back({i, std::exchange(first[last], std::uint32_t(waiting.size()))});
                                ++before[i];
                            }
                std::vector<std::uint32_t> ready;
                for (std::uint32_t i = 0; i < nets.size(); ++i)
                    if (before[i] == 0)
                        ready.push_back(i);
                oneapi::tbb::this_task_arena::isolate([&] {
                    oneapi::tbb::parallel_for_each(ready, [&](std::uint32_t i, oneapi::tbb::feeder<std::uint32_t> &more) {
                        each(nets[i]);
                        for (std::uint32_t at = first[i]; at != kNone; at = waiting[at].next)
                            if (std::atomic_ref(before[waiting[at].net]).fetch_sub(1, std::memory_order_acq_rel) == 1)
                                more.add(waiting[at].net);
                    });
                });
            }

        private:
            static constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

            struct Waiting
            {
                std::uint32_t net; // by its place in the order
                std::uint32_t next;
            };

            std::uint32_t columns_;
            std::vector<std::uint32_t> last_; // the last net in each square, by its place in the order
        };

        std::expected<void, std::string> check(const Problem &problem)
        {
            constexpr std::uint32_t kMost = std::numeric_limits<std::uint16_t>::max();
            if (problem.columns == 0 || problem.rows == 0 || problem.columns > kMost || problem.rows > kMost)
                return std::unexpected(std::format("a grid of {} by {} cells", problem.columns, problem.rows));
            if (problem.layers.empty() || problem.layers.size() > kMostLayers)
                return std::unexpected(std::format("{} layers: 1 to {} work", problem.layers.size(), kMostLayers));
            for (std::size_t i = 0; i < problem.nets.size(); ++i)
            {
                const GridNet &net = problem.nets[i];
                const std::span terminals(problem.terminals.data() + net.first_terminal, net.terminal_count);
                if (terminals.size() < 2)
                    continue;
                bool across = false, up = false;
                for (std::size_t layer = net.lowest; layer <= net.highest; ++layer)
                    (problem.layers[layer].horizontal ? across : up) = true;
                const bool same_row = std::ranges::all_of(terminals, [&](const GridTerminal &t) { return t.y == terminals[0].y; });
                const bool same_column = std::ranges::all_of(terminals, [&](const GridTerminal &t) { return t.x == terminals[0].x; });
                if ((!across && !same_column) || (!up && !same_row))
                    return std::unexpected(std::format("net {} has no {} layer", i, across ? "vertical" : "horizontal"));
            }
            return {};
        }
    }

    float overflow_of(float open, float used) { return used - open > kTolerance ? used - open : 0.0f; }

    void detail::tidy(GridRoute &route, const GridTerminal *terminals, std::size_t terminal_count)
    {
        // Each node is a cell on a layer; a step's direction comes from which
        // part of the two differs.
        const auto key = [](std::uint64_t layer, std::uint64_t x, std::uint64_t y) { return layer << 32 | y << 16 | x; };
        using Edge = std::pair<std::uint64_t, std::uint64_t>;
        std::vector<Edge> edges;
        for (const Piece &piece : route)
        {
            const std::uint64_t first = key(piece.layer1, piece.x1, piece.y1), last = key(piece.layer2, piece.x2, piece.y2);
            const std::uint64_t step = piece.via() ? key(1, 0, 0) : piece.x1 != piece.x2 ? key(0, 1, 0) : key(0, 0, 1);
            for (std::uint64_t at = first; at != last; at += step)
                edges.emplace_back(at, at + step);
        }
        std::ranges::sort(edges);
        edges.erase(std::ranges::unique(edges).begin(), edges.end());

        std::vector<std::uint64_t> nodes;
        nodes.reserve(edges.size() * 2);
        for (const auto &[a, b] : edges)
        {
            nodes.push_back(a);
            nodes.push_back(b);
        }
        std::ranges::sort(nodes);
        nodes.erase(std::ranges::unique(nodes).begin(), nodes.end());
        const auto index = [&](std::uint64_t node) { return std::uint32_t(std::ranges::lower_bound(nodes, node) - nodes.begin()); };

        std::vector<std::uint32_t> degree(nodes.size());
        std::vector<char> pinned(nodes.size());
        for (const GridTerminal &terminal : std::span(terminals, terminal_count))
            for (const std::uint8_t layer : {terminal.low, terminal.high})
                if (const std::uint32_t at = index(key(layer, terminal.x, terminal.y)); at < nodes.size() && nodes[at] == key(layer, terminal.x, terminal.y))
                    pinned[at] = true;
        for (const auto &[a, b] : edges)
        {
            ++degree[index(a)];
            ++degree[index(b)];
        }
        bool loose = edges.size() + 1 != nodes.size();
        for (std::size_t i = 0; i < nodes.size() && !loose; ++i)
            loose = degree[i] == 1 && !pinned[i];
        if (loose)
        {
            // The shortest way from the first terminal to each node, then
            // without the ends that lead nowhere.
            std::vector<std::vector<std::uint32_t>> near(nodes.size());
            for (const auto &[a, b] : edges)
            {
                near[index(a)].push_back(index(b));
                near[index(b)].push_back(index(a));
            }
            constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();
            std::vector<std::uint32_t> parent(nodes.size(), kNone), order{index(key(terminals[0].low, terminals[0].x, terminals[0].y))};
            parent[order[0]] = order[0];
            for (std::size_t i = 0; i < order.size(); ++i)
                for (const std::uint32_t next : near[order[i]])
                    if (parent[next] == kNone)
                    {
                        parent[next] = order[i];
                        order.push_back(next);
                    }
            std::vector<char> needed = pinned;
            for (std::size_t i = order.size(); i-- > 1;)
                needed[parent[order[i]]] |= needed[order[i]];
            edges.clear();
            for (std::size_t i = 1; i < order.size(); ++i)
                if (needed[order[i]])
                    edges.push_back(std::minmax(nodes[order[i]], nodes[parent[order[i]]]));
        }

        // Steps one after the other in one direction become one piece.
        const auto before = [&](const Edge &a, const Edge &b) {
            const auto line = [&](const Edge &edge) {
                const std::uint64_t step = edge.second - edge.first;
                // The part that varies goes last.
                const std::uint64_t mask = step == key(1, 0, 0) ? ~std::uint64_t(0) << 32 : step == key(0, 0, 1) ? std::uint64_t(0xffff) << 16 : std::uint64_t(0xffff);
                return std::tuple(step, edge.first & ~mask, edge.first & mask);
            };
            return line(a) < line(b);
        };
        std::ranges::sort(edges, before);
        route.clear();
        for (std::size_t i = 0; i < edges.size();)
        {
            const std::uint64_t first = edges[i].first, step = edges[i].second - first;
            std::uint64_t last = edges[i].second;
            for (++i; i < edges.size() && edges[i].first == last && edges[i].second - last == step; ++i)
                last = edges[i].second;
            route.push_back({std::uint16_t(first), std::uint16_t(first >> 16), std::uint16_t(last), std::uint16_t(last >> 16), std::uint8_t(first >> 32), std::uint8_t(last >> 32)});
        }
    }

    std::expected<Solution, std::string> solve(const Problem &problem, const Settings &settings, const std::function<void(const Round &)> &progress)
    {
        if (const auto checked = check(problem); !checked)
            return std::unexpected(checked.error());
        Usage usage(problem, settings);
        Solution solution;
        solution.routes.resize(problem.nets.size());

        const auto terminals_of = [&](const GridNet &net) { return std::span(problem.terminals.data() + net.first_terminal, net.terminal_count); };
        std::vector<Box> boxes(problem.nets.size());
        std::vector<std::uint32_t> all;
        for (std::uint32_t i = 0; i < problem.nets.size(); ++i)
        {
            if (problem.nets[i].terminal_count < 2)
                continue;
            const auto terminals = terminals_of(problem.nets[i]);
            Box box{terminals[0].x, terminals[0].y, terminals[0].x, terminals[0].y};
            for (const GridTerminal &t : terminals)
                box = {std::min<std::uint32_t>(box.x1, t.x), std::min<std::uint32_t>(box.y1, t.y), std::max<std::uint32_t>(box.x2, t.x), std::max<std::uint32_t>(box.y2, t.y)};
            boxes[i] = box;
            all.push_back(i);
        }
        // Short nets first: they have the fewest ways to go.
        std::ranges::stable_sort(all, {}, [&](std::uint32_t net) { return boxes[net].half_perimeter(); });

        const auto finish_round = [&](std::size_t nets) {
            Round round{.nets = nets};
            // Added up in the same parts and order with any number of threads.
            constexpr std::size_t kPart = 1 << 16;
            std::vector<std::pair<std::size_t, double>> parts((problem.open.size() + kPart - 1) / kPart);
            in_parallel(parts.size(), 1, [&](std::size_t part) {
                for (std::size_t cell = part * kPart; cell < std::min((part + 1) * kPart, problem.open.size()); ++cell)
                    if (const float over = usage.overflow(cell); over > 0.0f)
                    {
                        ++parts[part].first;
                        parts[part].second += over;
                    }
            });
            for (const auto &[cells, overflow] : parts)
            {
                round.overfull_cells += cells;
                round.overflow += overflow;
            }
            solution.rounds.push_back(round);
            if (progress)
                progress(round);
            return round.overflow;
        };

        Schedule schedule(problem);
        {
            std::vector<Tree> trees(problem.nets.size());
            in_parallel(all.size(), 64, [&](std::size_t i) {
                std::vector<le::Point> points;
                for (const GridTerminal &terminal : terminals_of(problem.nets[all[i]]))
                    points.push_back({terminal.x, terminal.y});
                trees[all[i]] = steiner_tree(points);
            });
            oneapi::tbb::enumerable_thread_specific<PatternRouter> routers([&] { return PatternRouter(problem, settings, usage); });
            // No way leaves the terminals' box.
            schedule.run(all, [&](std::uint32_t i) { return std::span(&boxes[i], 1); }, [&](std::uint32_t i) {
                const GridNet &net = problem.nets[i];
                GridRoute route = routers.local().route(net, trees[i]);
                detail::tidy(route, terminals_of(net).data(), net.terminal_count);
                usage.count(route, net.tracks, 1);
                solution.routes[i] = std::move(route);
            });
        }
        double least = finish_round(all.size());

        // Nets too long to be searched for as a whole.
        constexpr std::uint32_t kLong = 128;
        const auto is_long = [&](std::uint32_t net) { return boxes[net].half_perimeter() > kLong; };

        // What the routes changed since the best round were in it.
        std::vector<std::pair<std::uint32_t, GridRoute>> best;
        std::vector<char> in_best(problem.nets.size());
        struct Routers
        {
            SearchRouter search;
            PartRouter part;
            std::vector<Place> places;
        };
        oneapi::tbb::enumerable_thread_specific<Routers> routers;
        std::vector<std::vector<Box>> windows(problem.nets.size());
        // The search ends when so many rounds together don't take away a fair share
        // of the overflow: what's left has nowhere to go.
        constexpr std::size_t kPatience = 4;
        constexpr double kFairShare = 0.05;
        const auto stuck = [&] {
            const std::vector<Round> &rounds = solution.rounds;
            if (rounds.size() <= kPatience)
                return false;
            const auto lowest = [](auto first, auto last) { return std::ranges::min(std::ranges::subrange(first, last), {}, &Round::overflow).overflow; };
            const auto recent = rounds.end() - kPatience;
            return lowest(recent, rounds.end()) > (1.0 - kFairShare) * lowest(rounds.begin(), recent);
        };
        for (int round = 1; round <= settings.rounds && solution.rounds.back().overflow > 0.0 && !stuck(); ++round)
        {
            std::vector<char> overfull(all.size());
            in_parallel(all.size(), 256, [&](std::size_t i) { overfull[i] = usage.overfull(solution.routes[all[i]]); });
            std::vector<std::uint32_t> again;
            for (std::size_t i = 0; i < all.size(); ++i)
                if (overfull[i])
                    again.push_back(all[i]);
            if (again.empty())
                break; // only what was taken before is overfull
            for (const std::uint32_t net : again)
                if (!in_best[net])
                {
                    in_best[net] = true;
                    best.emplace_back(net, solution.routes[net]);
                }
            usage.next_round();
            // Room to go round, more each time.
            in_parallel(again.size(), 16, [&](std::size_t i) {
                const std::uint32_t net = again[i];
                const std::uint32_t margin = std::uint32_t(4 + 3 * round);
                if (is_long(net))
                    windows[net] = PartRouter::windows(problem, usage, solution.routes[net], margin);
                else
                    windows[net].assign(1, boxes[net].wider(margin + boxes[net].half_perimeter() / 8, problem));
            });
            schedule.run(again, [&](std::uint32_t i) { return std::span(windows[i]); }, [&](std::uint32_t i) {
                const GridNet &net = problem.nets[i];
                GridRoute &route = solution.routes[i];
                Routers &own = routers.local();
                if (is_long(i))
                {
                    for (const Box &window : windows[i])
                        own.part.route(problem, settings, usage, own.search, net, window, route);
                    return;
                }
                usage.count(route, net.tracks, -1);
                own.places.clear();
                for (const GridTerminal &terminal : terminals_of(net))
                    own.places.push_back({std::uint32_t(own.places.size()), terminal});
                route.clear();
                own.search.join(problem, settings, usage, net, windows[i].front(), own.places, route);
                detail::tidy(route, terminals_of(net).data(), net.terminal_count);
                usage.count(route, net.tracks, 1);
            });
            // Loops that new parts closed can be anywhere on a long route, so
            // they are taken out when no other net is being routed.
            std::vector<GridRoute> tidied(again.size());
            in_parallel(again.size(), 16, [&](std::size_t i) {
                if (!is_long(again[i]))
                    return;
                tidied[i] = solution.routes[again[i]];
                detail::tidy(tidied[i], terminals_of(problem.nets[again[i]]).data(), problem.nets[again[i]].terminal_count);
            });
            for (std::size_t i = 0; i < again.size(); ++i)
                if (GridRoute &route = solution.routes[again[i]]; is_long(again[i]) && tidied[i] != route)
                {
                    usage.count(route, problem.nets[again[i]].tracks, -1);
                    route = std::move(tidied[i]);
                    usage.count(route, problem.nets[again[i]].tracks, 1);
                }
            const double overflow = finish_round(again.size());
            if (overflow < least)
            {
                least = overflow;
                solution.best_round = solution.rounds.size() - 1;
                for (const auto &[net, route] : best)
                    in_best[net] = false;
                best.clear();
            }
        }
        for (auto &[net, route] : best)
        {
            const std::size_t tracks = problem.nets[net].tracks;
            usage.count(solution.routes[net], tracks, -1);
            usage.count(route, tracks, 1);
            solution.routes[net] = std::move(route);
        }

        solution.used.resize(problem.open.size());
        for (std::size_t cell = 0; cell < solution.used.size(); ++cell)
            solution.used[cell] = usage.used(cell);
        return solution;
    }
}
