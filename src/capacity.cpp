#include "grx/capacity.hpp"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace grx
{
    namespace
    {
        // Each cell's stretch of a track is looked at in this many parts.
        constexpr std::int64_t kParts = 16;

        template <class Each>
        void in_parallel(std::size_t count, std::size_t grain, const Each &each)
        {
            // Isolated: while it waits, this thread must not start another
            // task that wants the session's lock.
            oneapi::tbb::this_task_arena::isolate([&] {
                oneapi::tbb::parallel_for(oneapi::tbb::blocked_range<std::size_t>(0, count, grain), [&](const auto &range) {
                    for (std::size_t i = range.begin(); i != range.end(); ++i)
                        each(i);
                });
            });
        }

        le::Rect turned(const Transform &transform, const le::Rect &rect)
        {
            const le::Point a = transform.apply(rect.ll), b = transform.apply(rect.ur);
            return {{std::min(a.x, b.x), std::min(a.y, b.y)}, {std::max(a.x, b.x), std::max(a.y, b.y)}};
        }

        // A piece of metal, or of a layer where there may be none.
        struct Metal
        {
            le::Rect box{};
            std::int64_t space = -1; // what a wire must leave, if not the layer's own rule
            std::int64_t width = 0;  // to go by that rule, if not the box's
        };
        using ByLayer = std::vector<std::vector<Metal>>; // by layer of the range

        // Reads shapes, wires and vias as Metal on the layers of a range.
        class MetalReader
        {
        public:
            MetalReader(const le::Root &root, const std::vector<RoutingLayer> &layers, LayerRange range) : root_(root), count_(range.highest - range.lowest + 1)
            {
                for (std::uint32_t i = 0; i < count_; ++i)
                {
                    by_id_.emplace(layers[range.lowest + i].id, i);
                    by_name_.emplace(layers[range.lowest + i].name, i);
                }
            }

            std::size_t layers() const { return count_; }

            void shape(le::ShapeId id, le::LayoutId layout, ByLayer &metal, std::optional<std::int64_t> space = {}, std::optional<std::int64_t> width = {},
                       le::LayerId instead = {}) const
            {
                const le::ShapeData *shape = root_.get_shape(id);
                if (!shape)
                    return;
                Metal like{.space = shape->spacing.or_else([&] { return space; }).value_or(-1),
                           .width = shape->design_rule_width.or_else([&] { return width; }).value_or(0)};
                if (const auto layer = by_id_.find(shape->layer.valid() ? shape->layer : instead); layer != by_id_.end())
                {
                    std::vector<Metal> &out = metal[layer->second];
                    const auto add = [&](const le::Rect &box) {
                        like.box = box;
                        out.push_back(like);
                    };
                    const auto moved = [](le::Rect box, std::int64_t x, std::int64_t y) { return le::Rect{{box.ll.x + x, box.ll.y + y}, {box.ur.x + x, box.ur.y + y}}; };
                    const auto each = [&](const auto &iterate, const std::vector<le::Rect> &boxes) {
                        for (int i = 0; i < iterate.num_x; ++i)
                            for (int j = 0; j < iterate.num_y; ++j)
                                for (const le::Rect &box : boxes)
                                    add(moved(box, i * iterate.space_x, j * iterate.space_y));
                    };
                    for (const le::Rect &rect : shape->rects)
                        add(rect);
                    for (const le::RectIterate &iterate : shape->rect_iterates)
                        each(iterate, {iterate.rect});
                    for (const le::Polygon &polygon : shape->polygons)
                        for (const le::Rect &box : detail::cover(polygon.points))
                            add(box);
                    for (const le::PolygonIterate &iterate : shape->polygon_iterates)
                        each(iterate, detail::cover(iterate.polygon.points));
                    for (const le::Path &path : shape->paths)
                        for (const le::Rect &box : path_boxes(path))
                            add(box);
                    for (const le::PathIterate &iterate : shape->path_iterates)
                        each(iterate, path_boxes(iterate.path));
                }
                for (const le::ShapeVia &via : shape->vias)
                    this->via(find_via(layout, via.via_name), via.via_name, via.origin, via.orientation, via.width.value_or(0), metal);
                for (const le::ShapeViaIterate &via : shape->via_iterates)
                    for (int i = 0; i < via.num_x; ++i)
                        for (int j = 0; j < via.num_y; ++j)
                            this->via(find_via(layout, via.via_name), via.via_name, {via.origin.x + i * via.space_x, via.origin.y + j * via.space_y}, via.orientation,
                                      via.width.value_or(0), metal);
            }

            void wire(const le::WireData &wire, ByLayer &metal) const
            {
                if (const auto layer = by_id_.find(wire.layer); layer != by_id_.end())
                    for (const le::WireSegment &segment : wire.segments)
                    {
                        const le::Point from = le::wire_segment_start(segment), to = le::wire_segment_end(segment);
                        const std::int64_t half = le::wire_width(root_, wire, segment.width_index) / 2;
                        metal[layer->second].push_back({.box = around(from, to, half)});
                    }
                for (const le::WireVia &via : wire.vias)
                    this->via({via.layout_via, via.via}, le::wire_via_name(root_, via), {via.x, via.y}, via.orientation, le::wire_width(root_, wire, via.width_index), metal);
            }

        private:
            using FoundVia = std::pair<le::LayoutViaId, le::ViaId>;

            FoundVia find_via(le::LayoutId layout, const std::string &name) const
            {
                if (const le::LayoutViaId own = root_.get_layout(layout) ? root_.get_layout_via_by_name(layout, name) : le::LayoutViaId{}; root_.get_layout_via(own))
                    return {own, {}};
                return {{}, root_.get_via_by_name(name)};
            }

            // A wire reaches half its width past its ends.
            static le::Rect around(le::Point a, le::Point b, std::int64_t half)
            {
                return {{std::min(a.x, b.x) - half, std::min(a.y, b.y) - half}, {std::max(a.x, b.x) + half, std::max(a.y, b.y) + half}};
            }

            static std::vector<le::Rect> path_boxes(const le::Path &path)
            {
                std::vector<le::Rect> boxes;
                const auto &points = path.polygon.points;
                for (std::size_t i = 1; i < points.size(); ++i)
                    boxes.push_back(around(points[i - 1], points[i], path.width / 2));
                return boxes;
            }

            void via(const FoundVia &found, const std::string &name, le::Point at, std::optional<le::Orientation> orientation, std::int64_t width, ByLayer &metal) const
            {
                Transform turn = place(orientation.value_or(le::Orientation::N), {}, {});
                turn.dx = at.x;
                turn.dy = at.y;
                const auto add = [&](const std::string &layer, const le::Rect &box) {
                    if (const auto to = by_name_.find(layer); to != by_name_.end())
                        metal[to->second].push_back({.box = turned(turn, box)});
                };
                const bool own = root_.get_layout_via(found.first) != nullptr;
                if (!own && !root_.get_via(found.second))
                    return generated_via(name, width, add);
                const std::vector<le::ViaLayerId> &shapes = own ? root_.get_layout_via_layers(found.first) : root_.get_via_layers(found.second);
                for (const le::ViaLayerId id : shapes)
                {
                    const le::ViaLayerData &layer = *root_.get_via_layer(id);
                    for (const le::Rect &rect : layer.rects)
                        add(layer.layer_name, rect);
                    for (const le::Polygon &polygon : layer.polygons)
                        for (const le::Rect &box : detail::cover(polygon.points))
                            add(layer.layer_name, box);
                }
                const le::ViaRuleReferenceData *rule =
                    root_.get_via_rule_reference(own ? root_.get_layout_via_via_rule(found.first) : root_.get_via_via_rule(found.second));
                if (!shapes.empty() || !rule || !rule->cut_size)
                    return;
                const auto cuts = [](int count, std::int64_t size, std::int64_t space) { return count * size + (count - 1) * space; };
                const le::Point space = rule->cut_spacing.value_or(le::Point{}), middle = rule->origin.value_or(le::Point{});
                const std::int64_t half_x = cuts(rule->num_cut_cols.value_or(1), rule->cut_size->x, space.x) / 2,
                                   half_y = cuts(rule->num_cut_rows.value_or(1), rule->cut_size->y, space.y) / 2;
                const auto metal_around = [&](const std::string &layer, const std::optional<le::Point> &enclosure, const std::optional<le::Point> &offset) {
                    const le::Point more = enclosure.value_or(le::Point{}), move = offset.value_or(le::Point{});
                    const le::Point centre{middle.x + move.x, middle.y + move.y};
                    add(layer, {{centre.x - half_x - more.x, centre.y - half_y - more.y}, {centre.x + half_x + more.x, centre.y + half_y + more.y}});
                };
                metal_around(rule->bot_layer_name, rule->bot_enclosure, rule->bot_offset);
                metal_around(rule->top_layer_name, rule->top_enclosure, rule->top_offset);
            }

            // A VIARULE GENERATE named as a via fills the wires' crossing.
            void generated_via(const std::string &name, std::int64_t width, const auto &add) const
            {
                const le::ViaRuleId id = root_.get_via_rule_by_name(name);
                if (!root_.get_via_rule(id) || width <= 0)
                    return;
                for (const le::ViaRuleLayerId layer : root_.get_via_rule_layers(id))
                    add(root_.get_via_rule_layer(layer)->layer_name, {{-width / 2, -width / 2}, {width / 2, width / 2}});
            }

            const le::Root &root_;
            std::uint32_t count_;
            std::unordered_map<le::LayerId, std::uint32_t> by_id_;
            std::unordered_map<std::string, std::uint32_t> by_name_;
        };

        // Which parts of one layer's tracks something is in the way of.
        class Tracks
        {
        public:
            Tracks(const RoutingLayer &layer, const Grid &grid, std::vector<std::int64_t> places)
                : layer_(layer), grid_(grid), places_(std::move(places)), cells_(layer.horizontal() ? grid.columns : grid.rows), blocked_(places_.size() * cells_)
            {
            }

            // May be called on several threads.
            void block(const Metal &metal)
            {
                const bool across = layer_.horizontal();
                const auto along = [&](const le::Rect &box) { return across ? std::pair{box.ll.x, box.ur.x} : std::pair{box.ll.y, box.ur.y}; };
                const auto beside = [&](const le::Rect &box) { return across ? std::pair{box.ll.y, box.ur.y} : std::pair{box.ll.x, box.ur.x}; };
                auto [start, end] = along(metal.box);
                const auto [low, high] = beside(metal.box);
                const std::int64_t width = metal.width > 0 ? metal.width : std::min(end - start, high - low);
                const std::int64_t space = metal.space >= 0 ? metal.space : layer_.space(std::max(width, layer_.width), end - start);
                const auto [die_start, die_end] = along(grid_.die);
                start = std::max(start - space, die_start);
                end = std::min(end + space, die_end);
                if (start >= end)
                    return;
                const std::int64_t reach = space + layer_.width / 2;
                // A wire may be just that far away, but no nearer.
                auto track = std::ranges::upper_bound(places_, low - reach);
                const auto last = std::ranges::lower_bound(places_, high + reach);
                const std::uint32_t first_cell = across ? grid_.column(start) : grid_.row(start), last_cell = across ? grid_.column(end - 1) : grid_.row(end - 1);
                for (; track < last; ++track)
                    for (std::uint32_t cell = first_cell; cell <= last_cell; ++cell)
                    {
                        const auto [from, to] = along(across ? grid_.box(cell, 0) : grid_.box(0, cell));
                        const std::int64_t length = to - from;
                        const std::int64_t first = std::max<std::int64_t>((start - from) * kParts / length, 0),
                                           until = std::min<std::int64_t>(((end - from) * kParts + length - 1) / length, kParts);
                        if (first >= until)
                            continue;
                        const std::uint16_t parts = std::uint16_t(((1u << (until - first)) - 1u) << first);
                        std::uint16_t &at = blocked_[std::size_t(track - places_.begin()) * cells_ + cell];
                        std::atomic_ref(at).fetch_or(parts, std::memory_order_relaxed);
                    }
            }

            // Writes the open tracks of each cell, by row and column.
            void count(float *open) const
            {
                const bool across = layer_.horizontal();
                for (std::size_t track = 0; track < places_.size(); ++track)
                {
                    const std::uint32_t line = across ? grid_.row(places_[track]) : grid_.column(places_[track]);
                    for (std::uint32_t cell = 0; cell < cells_; ++cell)
                        open[across ? std::size_t(line) * grid_.columns + cell : std::size_t(cell) * grid_.columns + line] +=
                            float(longest_free(blocked_[track * cells_ + cell])) / float(kParts);
                }
            }

        private:
            static int longest_free(std::uint16_t blocked)
            {
                int length = 0;
                for (std::uint32_t free = std::uint16_t(~blocked); free != 0; free &= free << 1)
                    ++length;
                return length;
            }

            const RoutingLayer &layer_;
            const Grid &grid_;
            std::vector<std::int64_t> places_;
            std::size_t cells_;
            std::vector<std::uint16_t> blocked_; // by track, then cell along it: a bit for each part
        };
    }

    Grid::Grid(const le::Rect &die, std::int64_t cell) : die(die), cell(cell)
    {
        const auto count = [&](std::int64_t length) { return std::uint32_t(std::max<std::int64_t>((length + cell / 2) / cell, 1)); };
        columns = count(die.ur.x - die.ll.x);
        rows = count(die.ur.y - die.ll.y);
    }

    std::uint32_t Grid::find(std::int64_t at, std::uint32_t count) const
    {
        return std::uint32_t(std::clamp<std::int64_t>(at < 0 ? 0 : at / cell, 0, std::int64_t(count) - 1));
    }

    le::Rect Grid::box(std::uint32_t column, std::uint32_t row) const
    {
        return {{die.ll.x + column * cell, die.ll.y + row * cell},
                {column + 1 == columns ? die.ur.x : die.ll.x + (column + 1) * cell, row + 1 == rows ? die.ur.y : die.ll.y + (row + 1) * cell}};
    }

    le::Point Grid::middle(std::uint32_t column, std::uint32_t row) const
    {
        const le::Rect box = this->box(column, row);
        return {(box.ll.x + box.ur.x) / 2, (box.ll.y + box.ur.y) / 2};
    }

    std::vector<std::int64_t> track_places(const le::Root &root, le::LayoutId layout, const RoutingLayer &layer, const Grid &grid)
    {
        const bool across = layer.horizontal();
        const std::int64_t low = across ? grid.die.ll.y : grid.die.ll.x, high = across ? grid.die.ur.y : grid.die.ur.x;
        std::vector<std::int64_t> places;
        const auto add = [&](std::int64_t start, std::int64_t step, std::int64_t count) {
            if (step <= 0)
                count = std::min<std::int64_t>(count, 1);
            for (std::int64_t i = step > 0 && start < low ? (low - start + step - 1) / step : 0; i < count && start + i * step <= high; ++i)
                if (start + i * step >= low)
                    places.push_back(start + i * step);
        };
        for (const le::TrackId id : root.get_layout_tracks(layout))
        {
            const le::TrackData &track = *root.get_track(id);
            // Tracks at places along x run up.
            if (track.is_x != across && std::ranges::contains(track.layer_names, layer.name))
                add(track.start, track.step, track.count);
        }
        if (places.empty() && layer.pitch > 0)
        {
            const std::int64_t before = (low - layer.offset) / layer.pitch - 1;
            add(layer.offset + before * layer.pitch, layer.pitch, (high - low) / layer.pitch + 4);
        }
        std::ranges::sort(places);
        places.erase(std::ranges::unique(places).begin(), places.end());
        return places;
    }

    std::vector<float> open_tracks(const le::ext::ReadView &view, const PlacedPins &pins, le::LayoutId top, const std::vector<RoutingLayer> &layers, LayerRange range,
                                   const Grid &grid, const std::function<bool(le::RouteId)> &keeps)
    {
        const le::Root &root = view.root();
        const MetalReader reader(root, layers, range);
        const std::vector<std::pair<le::LayoutId, Transform>> layouts = pins.layouts();
        std::unordered_set<le::LayoutId> walked;
        for (const auto &[layout, transform] : layouts)
            walked.insert(layout);

        // What each Layout has of its own, and each cell, in its own place.
        std::unordered_map<le::LayoutId, ByLayer> layout_metal;
        std::unordered_map<le::DesignId, ByLayer> cell_metal;
        struct Placed
        {
            const ByLayer *metal;
            Transform transform;
        };
        std::vector<Placed> all;
        for (const auto &[layout, transform] : layouts)
        {
            const auto [own, added] = layout_metal.try_emplace(layout, reader.layers());
            if (added)
            {
                ByLayer &metal = own->second;
                for (const le::RouteId route : root.get_layout_routes(layout))
                {
                    const bool whole = keeps && keeps(route);
                    for (const le::WireId id : root.get_route_wires(route))
                        if (const le::WireData &wire = *root.get_wire(id); wire.is_special || whole)
                            reader.wire(wire, metal);
                    for (const le::ShapeId id : root.get_route_shapes(route))
                        if (root.get_shape(id)->is_special || whole)
                            reader.shape(id, layout, metal);
                }
                for (const le::BlockageId id : root.get_layout_blockages(layout))
                    if (const le::BlockageData &blockage = *root.get_blockage(id); blockage.kind == le::BlockageKind::ROUTING)
                        for (const le::ShapeId shape : root.get_blockage_shapes(id))
                            reader.shape(shape, layout, metal, blockage.spacing, blockage.design_rule_width,
                                         blockage.layer_name ? root.get_layer_by_name(*blockage.layer_name) : le::LayerId{});
            }
            all.push_back({&own->second, transform});
            for (const le::PlacementId id : root.get_layout_placements(layout))
            {
                const le::PlacementData &placement = *root.get_placement(id);
                // A block whose own Layout is one of these is there already.
                if (!placement.location || placement.placement_status == le::PlacementStatus::UNPLACED ||
                    walked.contains(root.get_design_layout(placement.reference_design)))
                    continue;
                const auto [cell, first] = cell_metal.try_emplace(placement.reference_design, reader.layers());
                if (first)
                {
                    const le::AbstractId abstract = root.get_design_abstract(placement.reference_design);
                    if (root.get_abstract(abstract))
                    {
                        for (const le::TerminalId terminal : root.get_abstract_terminals(abstract))
                            for (const le::TerminalPortId port : root.get_terminal_ports(terminal))
                                for (const le::ShapeId shape : root.get_terminal_port_shapes(port))
                                    reader.shape(shape, {}, cell->second);
                        for (const le::ObstructionId obstruction : root.get_abstract_obstructions(abstract))
                            for (const le::ShapeId shape : root.get_obstruction_shapes(obstruction))
                                reader.shape(shape, {}, cell->second);
                    }
                }
                all.push_back({&cell->second, transform * place(placement.orientation.value_or(le::Orientation::N), design_box(view, placement.reference_design), *placement.location)});
            }
        }

        const std::size_t cells = std::size_t(grid.columns) * grid.rows;
        std::vector<float> open(reader.layers() * cells);
        for (std::size_t layer = 0; layer < reader.layers(); ++layer)
        {
            const RoutingLayer &routing = layers[range.lowest + layer];
            Tracks tracks(routing, grid, track_places(root, top, routing, grid));
            in_parallel(all.size(), 64, [&](std::size_t i) {
                for (Metal metal : (*all[i].metal)[layer])
                {
                    metal.box = turned(all[i].transform, metal.box);
                    tracks.block(metal);
                }
            });
            tracks.count(open.data() + layer * cells);
        }
        return open;
    }

    std::vector<le::Rect> detail::cover(std::span<const le::Point> polygon)
    {
        std::vector<std::int64_t> levels;
        for (const le::Point &point : polygon)
            levels.push_back(point.y);
        std::ranges::sort(levels);
        levels.erase(std::ranges::unique(levels).begin(), levels.end());
        std::vector<le::Rect> boxes;
        // Between two levels no edge starts or ends, so the edges there are
        // in the same order all the way.
        for (std::size_t level = 1; level < levels.size(); ++level)
        {
            const std::int64_t low = levels[level - 1], high = levels[level];
            struct Side
            {
                double middle;
                std::int64_t left, right;
            };
            std::vector<Side> sides;
            for (std::size_t i = 0; i < polygon.size(); ++i)
            {
                const le::Point &a = polygon[i], &b = polygon[(i + 1) % polygon.size()];
                if (std::min(a.y, b.y) > low || std::max(a.y, b.y) < high || a.y == b.y)
                    continue;
                const auto at = [&](std::int64_t y) { return double(a.x) + double(b.x - a.x) * double(y - a.y) / double(b.y - a.y); };
                const auto [left, right] = std::minmax({at(low), at(high)});
                sides.push_back({(left + right) / 2.0, std::int64_t(std::floor(left)), std::int64_t(std::ceil(right))});
            }
            std::ranges::sort(sides, {}, &Side::middle);
            for (std::size_t i = 1; i < sides.size(); i += 2)
                boxes.push_back({{sides[i - 1].left, low}, {sides[i].right, high}});
        }
        return boxes;
    }
}
