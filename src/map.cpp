#include "grx/map.hpp"
#include "map_cache.hpp"
#include "map_overlay.hpp"
#include "parallel.hpp"
#include "state.hpp"

#include <le/extension_overlay.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace grx
{
    namespace
    {
        constexpr double kNoEnd = std::numeric_limits<double>::infinity();

        std::uint32_t premultiplied(std::uint32_t color, double opacity)
        {
            const auto alpha = std::uint32_t(std::lround(std::clamp(opacity, 0.0, 1.0) * 255.0));
            const auto part = [&](int shift) { return ((color >> shift & 255u) * alpha + 127u) / 255u << shift; };
            return alpha << 24 | part(16) | part(8) | part(0);
        }
    }

    std::vector<Range> default_ranges()
    {
        return {{0.0, 60.0, 0x3B6FB6, false}, {60.0, 70.0, 0x2A9D8F}, {70.0, 80.0, 0x9BC53D}, {80.0, 90.0, 0xF9C74F}, {90.0, 100.0, 0xF3722C}, {100.0, kNoEnd, 0xE5004C}};
    }

    std::expected<void, std::string> check_ranges(std::span<const Range> ranges)
    {
        if (ranges.size() > kMostRanges)
            return std::unexpected(std::format("{} ranges: up to {} work", ranges.size(), kMostRanges));
        double last = 0.0;
        for (const Range &range : ranges)
        {
            if (!std::isfinite(range.from) || range.from < 0.0)
                return std::unexpected("a range starts at 0 or more");
            if (!(range.to > range.from))
                return std::unexpected(std::format("a range has to end above its start: {:g} to {:g}", range.from, range.to));
            if (range.from < last)
                return std::unexpected(std::format("the range from {:g} starts before the one ahead of it ends, at {:g}", range.from, last));
            if (range.color > 0xFFFFFF)
                return std::unexpected("a color is #rrggbb");
            last = range.to;
        }
        return {};
    }

    std::expected<void, std::string> move_start(std::vector<Range> &ranges, std::size_t index, double from)
    {
        std::vector<Range> moved = ranges;
        if (index > 0 && moved[index - 1].to == moved[index].from)
            moved[index - 1].to = from;
        moved[index].from = from;
        return check_ranges(moved).transform([&] { ranges = std::move(moved); });
    }

    std::expected<void, std::string> move_end(std::vector<Range> &ranges, std::size_t index, double to)
    {
        std::vector<Range> moved = ranges;
        if (index + 1 < moved.size() && moved[index + 1].from == moved[index].to)
            moved[index + 1].from = to;
        moved[index].to = to;
        return check_ranges(moved).transform([&] { ranges = std::move(moved); });
    }

    void split_range(std::vector<Range> &ranges, std::size_t index)
    {
        Range upper = ranges[index];
        const double middle = std::isfinite(upper.to) ? (upper.from + upper.to) / 2.0 : upper.from + 20.0;
        ranges[index].to = upper.from = middle;
        ranges.insert(ranges.begin() + std::ptrdiff_t(index) + 1, upper);
    }

    std::vector<float> percent_used(const Congestion &congestion, std::span<const std::string> hidden)
    {
        const std::size_t cells = std::size_t(congestion.grid.columns) * congestion.grid.rows;
        std::vector<float> percent(cells, -1.0f);
        std::vector<std::size_t> shown;
        for (std::size_t layer = 0; layer < congestion.layers.size(); ++layer)
            if (!std::ranges::contains(hidden, congestion.layers[layer].name))
                shown.push_back(layer * cells);
        // A block of cells at a time, all its layers while it's in the cache.
        constexpr std::size_t kBlock = 4096;
        in_parallel((cells + kBlock - 1) / kBlock, 4, [&](std::size_t block) {
            const std::size_t first = block * kBlock, count = std::min(kBlock, cells - first);
            float *const at = percent.data() + first;
            for (const std::size_t layer : shown)
            {
                const float *const open = congestion.open.data() + layer + first, *const used = congestion.used.data() + layer + first;
                for (std::size_t i = 0; i < count; ++i)
                {
                    const float share = open[i] > 0.0f ? 100.0f * used[i] / open[i] : used[i] > 0.0f ? std::numeric_limits<float>::infinity() : -1.0f;
                    at[i] = std::max(at[i], share);
                }
            }
        });
        return percent;
    }

    const std::vector<float> &MapCache::percent(const std::shared_ptr<const Result> &result, const MapSettings &settings)
    {
        if (PercentKey key{result, settings.hidden}; percent_key_ != key)
        {
            percent_ = percent_used(result->congestion, settings.hidden);
            percent_key_ = std::move(key);
        }
        return percent_;
    }

    // Counts the cells of each range and makes the levels: the first one has a
    // pixel for each cell, and each other one for 2 by 2 pixels of the last.
    void MapCache::sort_into_ranges(const std::shared_ptr<const Result> &result, const MapSettings &settings)
    {
        const std::vector<float> &percent = this->percent(result, settings);
        LevelsKey key{percent_key_, {}};
        for (const Range &range : settings.ranges)
            key.ranges.emplace_back(range.from, range.to);
        if (!levels_.empty() && levels_key_ == key)
            return;
        const Grid &grid = result->congestion.grid;
        levels_.clear();
        levels_.push_back({grid.columns, grid.rows, std::vector<std::uint32_t>(percent.size())});
        std::vector<std::array<std::size_t, kMostRanges>> counts(grid.rows);
        in_parallel(grid.rows, 16, [&](std::size_t row) {
            std::array<std::size_t, kMostRanges> &in_row = counts[row];
            in_row.fill(0);
            for (std::size_t at = row * grid.columns; at < (row + 1) * grid.columns; ++at)
                for (std::size_t range = 0; range < settings.ranges.size(); ++range)
                    if (settings.ranges[range].holds(percent[at]))
                    {
                        ++in_row[range];
                        levels_[0].ranges[at] = 1u << range;
                        break;
                    }
        });
        counts_.assign(settings.ranges.size(), 0);
        for (const auto &in_row : counts)
            for (std::size_t range = 0; range < counts_.size(); ++range)
                counts_[range] += in_row[range];
        while (levels_.back().columns > 1 || levels_.back().rows > 1)
        {
            const Level &fine = levels_.back();
            Level coarse{(fine.columns + 1) / 2, (fine.rows + 1) / 2, {}};
            coarse.ranges.resize(std::size_t(coarse.columns) * coarse.rows);
            in_parallel(coarse.rows, 16, [&](std::size_t row) {
                for (std::size_t from = 2 * row; from < std::min<std::size_t>(2 * row + 2, fine.rows); ++from)
                    for (std::size_t column = 0; column < fine.columns; ++column)
                        coarse.ranges[row * coarse.columns + column / 2] |= fine.ranges[from * fine.columns + column];
            });
            levels_.push_back(std::move(coarse));
        }
        levels_key_ = std::move(key);
    }

    const std::vector<std::size_t> &MapCache::counts(const std::shared_ptr<const Result> &result, const MapSettings &settings)
    {
        sort_into_ranges(result, settings);
        return counts_;
    }

    std::shared_ptr<const MapImage> MapCache::image(const std::shared_ptr<const Result> &result, const MapSettings &settings, const MapPart &part)
    {
        sort_into_ranges(result, settings);
        ImageKey key{.levels = levels_key_, .part = part};
        for (std::size_t range = 0; range < settings.ranges.size(); ++range)
        {
            key.colors[range + 1] = premultiplied(settings.ranges[range].color, settings.opacity);
            key.on |= std::uint32_t(settings.ranges[range].on) << range;
        }
        if (image_ && image_key_ == key)
            return image_;
        const Level &level = levels_[part.level];
        const auto image = std::make_shared<MapImage>(part, std::vector<std::uint32_t>(std::size_t(part.columns) * part.rows));
        in_parallel(part.rows, 32, [&](std::size_t row) {
            const std::uint32_t *const from = level.ranges.data() + std::min<std::size_t>(part.row + row, level.rows - 1) * level.columns;
            std::uint32_t *const to = image->pixels.data() + row * part.columns;
            // Ranges are in order, so the highest bit is the fullest cell's.
            for (std::uint32_t column = 0; column < part.columns; ++column)
                to[column] = key.colors[std::size_t(std::bit_width(from[std::min(part.column + column, level.columns - 1)] & key.on))];
        });
        image_ = image;
        image_key_ = std::move(key);
        return image_;
    }

    void draw_map(le::ext::OverlayContext &ctx)
    {
        std::shared_ptr<const Result> result;
        std::shared_ptr<const MapImage> image;
        const std::uint64_t database = ctx.root().serial();
        const le::Rect seen = ctx.visible_area();
        ctx.with_data<State>([&](State &state) {
            if (!state.map.on || !state.result || state.database != database || state.result->congestion.layout != ctx.current_layout())
                return;
            const Grid &grid = state.result->congestion.grid;
            if (seen.ur.x < grid.die.ll.x || seen.ll.x > grid.die.ur.x || seen.ur.y < grid.die.ll.y || seen.ll.y > grid.die.ur.y)
                return;
            result = state.result;
            // Only what is on show, a cell or more to each pixel.
            const double cells = std::min(std::ceil(1.0 / (double(grid.cell) * ctx.scale())), double(std::max(grid.columns, grid.rows)));
            MapPart part{.level = std::uint32_t(std::bit_width(std::uint32_t(cells) - 1))};
            const auto cut = [&](std::uint32_t first, std::uint32_t last, std::uint32_t count, std::uint32_t &start, std::uint32_t &length) {
                start = first >> part.level;
                length = ((last + 1 == count ? count : last) >> part.level) - start + 1;
            };
            cut(grid.column(seen.ll.x), grid.column(seen.ur.x), grid.columns, part.column, part.columns);
            cut(grid.row(seen.ll.y), grid.row(seen.ur.y), grid.rows, part.row, part.rows);
            image = state.map_cache.image(result, state.map, part);
        });
        if (!image)
            return;

        const Grid &grid = result->congestion.grid;
        const MapPart &part = image->part;
        // The canvas may draw after this returns, so the image keeps the pixels.
        BLImage pixels;
        if (pixels.create_from_data(int(part.columns), int(part.rows), BL_FORMAT_PRGB32, const_cast<std::uint32_t *>(image->pixels.data()), std::intptr_t(part.columns) * 4,
                                    BL_DATA_ACCESS_READ, [](void *, void *, void *held) noexcept { delete static_cast<std::shared_ptr<const MapImage> *>(held); },
                                    new std::shared_ptr<const MapImage>(image)) != BL_SUCCESS)
            return;
        const BLPoint low = ctx.to_pixel(grid.die.ll), high = ctx.to_pixel(grid.die.ur);
        const std::int64_t across = grid.cell << part.level;
        const BLPoint start = ctx.to_pixel({grid.die.ll.x + part.column * across, grid.die.ll.y + part.row * across});
        BLContext &canvas = ctx.canvas();
        canvas.clip_to_rect(BLRect(std::min(low.x, high.x), std::min(low.y, high.y), std::abs(high.x - low.x), std::abs(high.y - low.y)));
        // The image's rows go up the die, and the view may be mirrored.
        const double side = double(across) * ctx.scale();
        canvas.apply_transform(BLMatrix2D(high.x < low.x ? -side : side, 0.0, 0.0, high.y < low.y ? -side : side, start.x, start.y));
        canvas.set_pattern_quality(BL_PATTERN_QUALITY_NEAREST);
        canvas.blit_image(BLPoint(0.0, 0.0), pixels);
    }

    std::expected<void, std::string> check_map_settings(const MapSettings &settings)
    {
        if (!(settings.opacity >= 0.0 && settings.opacity <= 1.0))
            return std::unexpected("the opacity is from 0 to 1");
        return check_ranges(settings.ranges);
    }

    MapSettings map_settings(const le::ext::ExtensionContext &ctx)
    {
        return ctx.other("grx")->with_data<State>([](const State &state) { return state.map; });
    }

    std::expected<void, std::string> set_map_settings(le::ext::ExtensionContext &ctx, MapSettings settings)
    {
        if (const auto good = check_map_settings(settings); !good)
            return good;
        ctx.other("grx")->with_data<State>([&](State &state) { state.map = std::move(settings); });
        ctx.request_redraw();
        return {};
    }

    std::vector<std::size_t> cells_in_ranges(const le::ext::ExtensionContext &ctx, const le::ext::ReadView &view)
    {
        return with_state(ctx, view.root().serial(), [](State &state) {
            return state.result ? state.map_cache.counts(state.result, state.map) : std::vector<std::size_t>{};
        });
    }
}
