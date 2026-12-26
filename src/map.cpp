#include "grx/map.hpp"
#include "map_cache.hpp"
#include "map_overlay.hpp"
#include "state.hpp"

#include <le/extension_overlay.hpp>

#include <algorithm>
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

        const Range *range_of(const std::vector<Range> &ranges, float percent)
        {
            const auto found = std::ranges::find_if(ranges, [&](const Range &range) { return range.holds(percent); });
            return found == ranges.end() ? nullptr : &*found;
        }
    }

    std::vector<Range> default_ranges()
    {
        return {{0.0, 60.0, 0x3B6FB6, false}, {60.0, 70.0, 0x2A9D8F}, {70.0, 80.0, 0x9BC53D}, {80.0, 90.0, 0xF9C74F}, {90.0, 100.0, 0xF3722C}, {100.0, kNoEnd, 0xE5004C}};
    }

    std::expected<void, std::string> check_ranges(std::span<const Range> ranges)
    {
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

    std::vector<float> percent_used(const Congestion &congestion, Shown shown, const std::string &layer)
    {
        const std::size_t cells = std::size_t(congestion.grid.columns) * congestion.grid.rows;
        std::vector<float> percent(cells, -1.0f);
        const auto share = [](float open, float used) {
            return open > 0.0f ? 100.0f * used / open : used > 0.0f ? std::numeric_limits<float>::infinity() : -1.0f;
        };
        if (shown == Shown::WORST)
        {
            for (std::size_t at = 0; at < congestion.open.size(); ++at)
                percent[at % cells] = std::max(percent[at % cells], share(congestion.open[at], congestion.used[at]));
            return percent;
        }
        std::vector<float> open(cells), used(cells);
        for (std::size_t i = 0; i < congestion.layers.size(); ++i)
        {
            const Congestion::Layer &each = congestion.layers[i];
            if (shown == Shown::LAYER ? each.name != layer : each.horizontal != (shown == Shown::HORIZONTAL))
                continue;
            for (std::size_t cell = 0; cell < cells; ++cell)
            {
                open[cell] += congestion.open[i * cells + cell];
                used[cell] += congestion.used[i * cells + cell];
            }
        }
        for (std::size_t cell = 0; cell < cells; ++cell)
            percent[cell] = share(open[cell], used[cell]);
        return percent;
    }

    const std::vector<float> &MapCache::percent(const std::shared_ptr<const Result> &result, const MapSettings &settings)
    {
        if (PercentKey key{result, settings.shown, settings.layer}; percent_key_ != key)
        {
            percent_ = percent_used(result->congestion, settings.shown, settings.layer);
            percent_key_ = std::move(key);
        }
        return percent_;
    }

    const std::vector<std::size_t> &MapCache::counts(const std::shared_ptr<const Result> &result, const MapSettings &settings)
    {
        const std::vector<float> &percent = this->percent(result, settings);
        if (CountsKey key{percent_key_, settings.ranges}; counts_key_ != key)
        {
            counts_.assign(settings.ranges.size(), 0);
            for (const float each : percent)
                if (const Range *range = range_of(settings.ranges, each))
                    ++counts_[std::size_t(range - settings.ranges.data())];
            counts_key_ = std::move(key);
        }
        return counts_;
    }

    std::shared_ptr<const MapImage> MapCache::image(const std::shared_ptr<const Result> &result, const MapSettings &settings, std::uint32_t step)
    {
        const std::vector<float> &percent = this->percent(result, settings);
        ImageKey key{{percent_key_, settings.ranges}, settings.opacity, step};
        if (image_ && image_key_ == key)
            return image_;
        const Grid &grid = result->congestion.grid;
        const auto image = std::make_shared<MapImage>();
        image->step = step;
        image->columns = grid.columns / step + 1;
        image->rows = grid.rows / step + 1;
        image->pixels.assign(std::size_t(image->columns) * image->rows, 0u);
        // Of the cells in a pixel that have a color, the fullest one's.
        std::vector<float> fullest(image->pixels.size(), -1.0f);
        for (std::uint32_t row = 0; row <= grid.rows; ++row)
            for (std::uint32_t column = 0; column <= grid.columns; ++column)
            {
                const float each = percent[std::size_t(std::min(row, grid.rows - 1)) * grid.columns + std::min(column, grid.columns - 1)];
                const std::size_t at = std::size_t(row / step) * image->columns + column / step;
                if (each <= fullest[at])
                    continue;
                if (const Range *range = range_of(settings.ranges, each); range && range->on)
                {
                    fullest[at] = each;
                    image->pixels[at] = premultiplied(range->color, settings.opacity);
                }
            }
        image_ = image;
        image_key_ = std::move(key);
        return image_;
    }

    void draw_map(le::ext::OverlayContext &ctx)
    {
        std::shared_ptr<const Result> result;
        std::shared_ptr<const MapImage> image;
        const std::uint64_t database = ctx.root().serial();
        ctx.with_data<State>([&](State &state) {
            if (!state.map.on || !state.result || state.database != database || state.result->congestion.layout != ctx.current_layout())
                return;
            result = state.result;
            // A pixel shows one cell or more.
            const double cell_pixels = double(result->congestion.grid.cell) * ctx.scale();
            const double most = std::max(result->congestion.grid.columns, result->congestion.grid.rows);
            image = state.map_cache.image(result, state.map, std::uint32_t(std::clamp(std::ceil(1.0 / cell_pixels), 1.0, most)));
        });
        if (!image)
            return;

        const Grid &grid = result->congestion.grid;
        // The canvas may draw after this returns, so the image keeps the pixels.
        BLImage pixels;
        if (pixels.create_from_data(int(image->columns), int(image->rows), BL_FORMAT_PRGB32, const_cast<std::uint32_t *>(image->pixels.data()),
                                    std::intptr_t(image->columns) * 4, BL_DATA_ACCESS_READ, [](void *, void *, void *held) noexcept {
                                        delete static_cast<std::shared_ptr<const MapImage> *>(held);
                                    }, new std::shared_ptr<const MapImage>(image)) != BL_SUCCESS)
            return;
        const BLPoint low = ctx.to_pixel(grid.die.ll), high = ctx.to_pixel(grid.die.ur);
        BLContext &canvas = ctx.canvas();
        canvas.clip_to_rect(BLRect(std::min(low.x, high.x), std::min(low.y, high.y), std::abs(high.x - low.x), std::abs(high.y - low.y)));
        // The image's rows go up the die, and the view may be mirrored.
        const double side = double(grid.cell) * image->step * ctx.scale();
        canvas.apply_transform(BLMatrix2D(high.x < low.x ? -side : side, 0.0, 0.0, high.y < low.y ? -side : side, low.x, low.y));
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
