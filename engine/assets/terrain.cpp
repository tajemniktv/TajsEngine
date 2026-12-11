#include "engine/assets/terrain.h"
#include "engine/assets/asset_database.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::assets {
namespace {
float height(TerrainSource const& source, unsigned x, unsigned z) {
    return source.heights.empty() ? 0.0F : source.heights[static_cast<std::size_t>(z) * source.columns + x];
}

template <class Sample> float bilinear(unsigned width, unsigned height, float u, float v, Sample const& sample) {
    auto const x = std::clamp(u, 0.0F, 1.0F) * static_cast<float>(width - 1U);
    auto const y = std::clamp(v, 0.0F, 1.0F) * static_cast<float>(height - 1U);
    auto const left = static_cast<unsigned>(x);
    auto const top = static_cast<unsigned>(y);
    auto const right = std::min(left + 1U, width - 1U);
    auto const bottom = std::min(top + 1U, height - 1U);
    return std::lerp(std::lerp(sample(left, top), sample(right, top), x - static_cast<float>(left)),
                     std::lerp(sample(left, bottom), sample(right, bottom), x - static_cast<float>(left)), y - static_cast<float>(top));
}

template <class Sample>
TerrainSource sample_heightmap(TerrainSource const& settings, unsigned width, unsigned height, std::size_t pixel_count,
                               Sample const& sample) {
    validate_terrain(settings);
    if (width == 0U || height == 0U || static_cast<std::uint64_t>(width) * height * 4U != pixel_count) {
        throw std::invalid_argument("A terrain heightmap requires a complete RGBA image.");
    }
    TerrainSource result = settings;
    result.heights.resize(static_cast<std::size_t>(result.columns) * result.rows);
    for (unsigned z = 0U; z < result.rows; ++z) {
        for (unsigned x = 0U; x < result.columns; ++x) {
            result.heights[static_cast<std::size_t>(z) * result.columns + x] =
                width == result.columns && height == result.rows
                    ? sample(x, z)
                    : bilinear(width, height, static_cast<float>(x) / static_cast<float>(result.columns - 1U),
                               static_cast<float>(z) / static_cast<float>(result.rows - 1U), sample);
        }
    }
    validate_terrain(result);
    return result;
}
} // namespace

void validate_terrain(TerrainSource const& source) {
    if (source.columns < 2U || source.rows < 2U || source.columns > 1025U || source.rows > 1025U || source.chunk_cells < 8U ||
        source.chunk_cells > 1024U || !std::has_single_bit(source.chunk_cells) || !std::isfinite(source.lod_error_pixels) ||
        source.lod_error_pixels < 0 || source.lod_error_pixels > 64.0F ||
        (!source.heights.empty() && source.heights.size() != static_cast<std::size_t>(source.columns) * source.rows)) {
        throw std::invalid_argument(
            "Terrain needs 2 to 1025 samples per axis, a power-of-two chunk size from 8 to 1024 cells, and a finite LOD error from 0 to 64 pixels.");
    }
    auto const positive = [](float value, float maximum) { return std::isfinite(value) && value >= 0.001F && value <= maximum; };
    if (!positive(source.width_m, 100'000.0F) || !positive(source.depth_m, 100'000.0F) || !positive(source.height_scale_m, 100'000.0F) ||
        !positive(source.uv_tile_m, 100'000.0F) ||
        !std::ranges::all_of(source.heights, [](float value) { return std::isfinite(value) && std::abs(value) <= 10'000.0F; })) {
        throw std::invalid_argument("Terrain dimensions and heights must be finite and within supported scene ranges.");
    }
    for (unsigned side = 0; side < 4; ++side) {
        auto const& edge = source.halo[side];
        if (!edge.empty() && (edge.size() != (side < 2 ? source.rows : source.columns) ||
                              !std::ranges::all_of(edge, [](float value) { return std::isfinite(value) && std::abs(value) <= 10000.F; }))) {
            throw std::invalid_argument("Invalid terrain region border.");
        }
    }
    for (float origin : source.uv_origin_m) {
        if (!std::isfinite(origin) || std::abs(origin) > 4.e9F) {
            throw std::invalid_argument("Invalid terrain texture origin.");
        }
    }
    if (!source.cutout_cells.empty() && (source.cutout_cells.size() != static_cast<std::size_t>(source.columns - 1U) * (source.rows - 1U) ||
                                         !std::ranges::all_of(source.cutout_cells, [](auto cell) { return cell <= 1U; }))) {
        throw std::invalid_argument("A terrain cutout map needs one binary value per cell.");
    }
}

TerrainSource resize_terrain(TerrainSource const& source, unsigned columns, unsigned rows) {
    validate_terrain(source);
    TerrainSource result = source;
    result.halo = {};
    result.columns = columns;
    result.rows = rows;
    result.heights.clear();
    result.cutout_cells.clear();
    validate_terrain(result);
    if (!source.cutout_cells.empty()) {
        auto const index = [](unsigned cell, unsigned cells, unsigned source_cells) {
            return ((2U * cell + 1U) * source_cells) / (2U * cells);
        };
        for (unsigned z = 0; z + 1U < rows; ++z) {
            for (unsigned x = 0; x + 1U < columns; ++x) {
                if (terrain_cell_cutout(source, index(x, columns - 1U, source.columns - 1U), index(z, rows - 1U, source.rows - 1U))) {
                    if (result.cutout_cells.empty()) {
                        result.cutout_cells.resize(static_cast<std::size_t>(columns - 1U) * (rows - 1U));
                    }
                    result.cutout_cells[static_cast<std::size_t>(z) * (columns - 1U) + x] = 1U;
                }
            }
        }
    }
    if (source.heights.empty()) {
        return result;
    }
    result.heights.resize(static_cast<std::size_t>(columns) * rows);
    for (unsigned z = 0U; z < rows; ++z) {
        for (unsigned x = 0U; x < columns; ++x) {
            result.heights[static_cast<std::size_t>(z) * columns + x] = bilinear(
                source.columns, source.rows, static_cast<float>(x) / static_cast<float>(columns - 1U),
                static_cast<float>(z) / static_cast<float>(rows - 1U), [&](unsigned sx, unsigned sz) { return height(source, sx, sz); });
        }
    }
    return result;
}

TerrainSource terrain_from_heightmap(TerrainSource const& settings, core::RgbaImage const& image) {
    return sample_heightmap(settings, image.width, image.height, image.pixels.size(), [&](unsigned x, unsigned y) {
        auto const* pixel = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + x) * 4U;
        return (0.2126F * pixel[0] + 0.7152F * pixel[1] + 0.0722F * pixel[2]) / 255.0F;
    });
}

TerrainSource terrain_from_heightmap(TerrainSource const& settings, core::LinearImage const& image) {
    return sample_heightmap(settings, image.width, image.height, image.pixels.size(), [&](unsigned x, unsigned y) {
        auto const* pixel = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + x) * 4U;
        if (pixel[0] == pixel[1] && pixel[1] == pixel[2]) {
            return pixel[0];
        }
        return 0.2126F * pixel[0] + 0.7152F * pixel[1] + 0.0722F * pixel[2];
    });
}

namespace {
bool finite_point(TerrainStrokePoint const& point) { return std::isfinite(point[0]) && std::isfinite(point[1]); }

void validate_brush(TerrainBrush const& brush) {
    if (!std::isfinite(brush.x_m) || !std::isfinite(brush.z_m) || !std::isfinite(brush.radius_m) || brush.radius_m <= 0.0F ||
        !std::isfinite(brush.strength_m) || brush.strength_m < 0.0F || !std::isfinite(brush.target_height_m)) {
        throw std::invalid_argument("A terrain brush needs a finite center, positive radius, and nonnegative strength.");
    }
    if (brush.mode < TerrainBrushMode::Raise || brush.mode > TerrainBrushMode::EraseFoliage) {
        throw std::invalid_argument("Unknown terrain brush mode.");
    }
    if (brush.mask && (brush.mask->width == 0U || brush.mask->height == 0U || brush.mask->width > 1024U || brush.mask->height > 1024U ||
                       brush.mask->pixels.size() != static_cast<std::size_t>(brush.mask->width) * brush.mask->height * 4U)) {
        throw std::invalid_argument("A terrain brush mask needs a complete RGBA image at most 1024 pixels per axis.");
    }
    if (brush.mode == TerrainBrushMode::Slope &&
        (!brush.slope || !finite_point(brush.slope->start) || !finite_point(brush.slope->end) || brush.slope->start == brush.slope->end ||
         !std::isfinite(brush.slope->start_height_m) || !std::isfinite(brush.slope->end_height_m))) {
        throw std::invalid_argument("A terrain slope needs two distinct horizontal points with finite heights.");
    }
}

float brush_mask_weight(TerrainBrush const& brush, double dx, double dz) {
    if (!brush.mask) {
        return 1.F;
    }
    auto const& image = *brush.mask;
    auto const  u = static_cast<float>(.5 + .5 * dx / brush.radius_m);
    auto const  v = static_cast<float>(.5 + .5 * dz / brush.radius_m);
    return bilinear(image.width, image.height, u, v, [&](unsigned x, unsigned z) {
        auto const* pixel = image.pixels.data() + (static_cast<std::size_t>(z) * image.width + x) * 4U;
        auto const  weight = (.2126F * pixel[0] + .7152F * pixel[1] + .0722F * pixel[2]) / 255.F;
        return weight * (static_cast<float>(pixel[3]) / 255.F);
    });
}

struct BrushBounds {
    unsigned    first_x = 0, first_z = 0, end_x = 0, end_z = 0;
    std::size_t samples = 0;
};

BrushBounds brush_bounds(TerrainSource const& source, TerrainBrush const& brush) {
    double const min_x = (static_cast<double>(brush.x_m) - brush.radius_m + source.width_m * .5) * (source.columns - 1U) / source.width_m;
    double const max_x = (static_cast<double>(brush.x_m) + brush.radius_m + source.width_m * .5) * (source.columns - 1U) / source.width_m;
    double const min_z = (static_cast<double>(brush.z_m) - brush.radius_m + source.depth_m * .5) * (source.rows - 1U) / source.depth_m;
    double const max_z = (static_cast<double>(brush.z_m) + brush.radius_m + source.depth_m * .5) * (source.rows - 1U) / source.depth_m;
    if (min_x > source.columns - 1U || max_x < 0 || min_z > source.rows - 1U || max_z < 0) {
        return {};
    }
    BrushBounds result{.first_x = static_cast<unsigned>(std::clamp(std::floor(min_x), 0.0, static_cast<double>(source.columns - 1U))),
                       .first_z = static_cast<unsigned>(std::clamp(std::floor(min_z), 0.0, static_cast<double>(source.rows - 1U))),
                       .end_x = static_cast<unsigned>(std::clamp(std::ceil(max_x), 0.0, static_cast<double>(source.columns - 1U))),
                       .end_z = static_cast<unsigned>(std::clamp(std::ceil(max_z), 0.0, static_cast<double>(source.rows - 1U)))};
    result.samples = static_cast<std::size_t>(result.end_x - result.first_x + 1U) * (result.end_z - result.first_z + 1U);
    return result;
}

bool apply_cutout_dab(TerrainSource& source, TerrainBrush const& brush, BrushBounds const& bounds) {
    auto const cut = brush.mode == TerrainBrushMode::Cut;
    auto const columns = source.columns - 1U;
    auto const rows = source.rows - 1U;
    auto const step_x = static_cast<double>(source.width_m) / columns;
    auto const step_z = static_cast<double>(source.depth_m) / rows;
    bool       changed = false;
    for (unsigned z = bounds.first_z; z < std::min(bounds.end_z, rows); ++z) {
        for (unsigned x = bounds.first_x; x < std::min(bounds.end_x, columns); ++x) {
            auto const dx = (x + .5) * step_x - source.width_m * .5 - brush.x_m;
            auto const dz = (z + .5) * step_z - source.depth_m * .5 - brush.z_m;
            // Brush overlap with the cell rectangle also permits editing with a brush
            // smaller than a cell. Touching only its boundary leaves the cell intact.
            if (std::hypot(std::max(0.0, std::abs(dx) - step_x * .5), std::max(0.0, std::abs(dz) - step_z * .5)) >= brush.radius_m ||
                terrain_cell_cutout(source, x, z) == cut) {
                continue;
            }
            if (source.cutout_cells.empty()) {
                source.cutout_cells.resize(static_cast<std::size_t>(columns) * rows);
            }
            source.cutout_cells[static_cast<std::size_t>(z) * columns + x] = static_cast<std::uint8_t>(cut);
            changed = true;
        }
    }
    return changed;
}

bool apply_dab(TerrainSource& source, TerrainBrush const& brush) {
    auto const bounds = brush_bounds(source, brush);
    if (bounds.samples == 0U) {
        return false;
    }
    if (brush.mode == TerrainBrushMode::Cut || brush.mode == TerrainBrushMode::Fill) {
        return apply_cutout_dab(source, brush, bounds);
    }
    if (brush.strength_m == 0.0F) {
        return false;
    }
    struct Update {
        std::size_t index;
        float       value;
    };
    std::vector<Update> updates;
    updates.reserve(bounds.samples);
    auto const slope_height = [&](double x, double z) {
        auto const& slope = *brush.slope;
        auto const  dx = static_cast<double>(slope.end[0]) - slope.start[0];
        auto const  dz = static_cast<double>(slope.end[1]) - slope.start[1];
        auto const  t = std::clamp(((x - slope.start[0]) * dx + (z - slope.start[1]) * dz) / (dx * dx + dz * dz), 0.0, 1.0);
        return std::lerp(static_cast<double>(slope.start_height_m), static_cast<double>(slope.end_height_m), t);
    };
    for (unsigned z = bounds.first_z; z <= bounds.end_z; ++z) {
        for (unsigned x = bounds.first_x; x <= bounds.end_x; ++x) {
            double const px = (static_cast<double>(x) / (source.columns - 1U) - .5) * source.width_m;
            double const pz = (static_cast<double>(z) / (source.rows - 1U) - .5) * source.depth_m;
            double const distance = std::hypot(px - brush.x_m, pz - brush.z_m) / brush.radius_m;
            if (distance >= 1.0) {
                continue;
            }
            double const falloff =
                (1.0 - distance * distance) * (1.0 - distance * distance) * brush_mask_weight(brush, px - brush.x_m, pz - brush.z_m);
            float const before = height(source, x, z);
            double      after = before;
            if (brush.mode == TerrainBrushMode::Raise || brush.mode == TerrainBrushMode::Lower) {
                double const delta = falloff * brush.strength_m / source.height_scale_m;
                if (delta > 20'000.0) {
                    throw std::invalid_argument("The stroke would exceed the supported terrain height range.");
                }
                // Samples are float32. Round the additive increment once at
                // that same precision so a matched raise/lower on a flat field
                // cancels exactly instead of retaining its double-rounding tail.
                float const increment = static_cast<float>(delta);
                after += brush.mode == TerrainBrushMode::Raise ? increment : -increment;
            } else {
                double target =
                    (brush.mode == TerrainBrushMode::Slope ? slope_height(px, pz) : brush.target_height_m) / source.height_scale_m;
                if (brush.mode == TerrainBrushMode::Smooth) {
                    target = 0;
                    unsigned count = 0U;
                    for (unsigned row = z == 0U ? 0U : z - 1U; row <= std::min(z + 1U, source.rows - 1U); ++row) {
                        for (unsigned column = x == 0U ? 0U : x - 1U; column <= std::min(x + 1U, source.columns - 1U); ++column) {
                            target += height(source, column, row);
                            ++count;
                        }
                    }
                    target /= count;
                }
                double const maximum_delta = brush.strength_m * falloff / source.height_scale_m;
                after += std::clamp(target - before, -maximum_delta, maximum_delta);
            }
            if (!std::isfinite(after) || std::abs(after) > 10'000.0) {
                throw std::invalid_argument("The stroke would exceed the supported terrain height range.");
            }
            if (static_cast<float>(after) != before) {
                updates.push_back({static_cast<std::size_t>(z) * source.columns + x, static_cast<float>(after)});
            }
        }
    }
    if (updates.empty()) {
        return false;
    }
    if (source.heights.empty()) {
        source.heights.resize(static_cast<std::size_t>(source.columns) * source.rows);
    }
    // Defer every write until all samples have been read. Smooth therefore
    // cannot feed updated neighbors back into the same dab.
    for (auto const& update : updates) {
        source.heights[update.index] = update.value;
    }
    return true;
}

constexpr std::size_t maximum_stroke_dabs = 8192U;

std::vector<TerrainStrokePoint> stroke_dabs(TerrainBrush const& brush, std::span<TerrainStrokePoint const> points) {
    double const spacing = static_cast<double>(brush.radius_m) * .25;
    double       total = 0;
    for (std::size_t index = 1U; index < points.size(); ++index) {
        total += std::hypot(static_cast<double>(points[index][0]) - points[index - 1U][0],
                            static_cast<double>(points[index][1]) - points[index - 1U][1]);
    }
    if (total / spacing > maximum_stroke_dabs - 2U) {
        throw std::invalid_argument("The stroke is too long for this radius; increase the radius or use shorter strokes.");
    }
    std::vector<TerrainStrokePoint> result;
    result.reserve(static_cast<std::size_t>(total / spacing) + 2U);
    result.push_back(points.front());
    double distance = 0;
    double next = spacing;
    for (std::size_t index = 1U; index < points.size(); ++index) {
        auto const&  from = points[index - 1U];
        auto const&  to = points[index];
        double const dx = static_cast<double>(to[0]) - from[0];
        double const dz = static_cast<double>(to[1]) - from[1];
        double const length = std::hypot(dx, dz);
        if (length == 0.0) {
            continue;
        }
        while (next <= distance + length) {
            double const fraction = (next - distance) / length;
            result.push_back({static_cast<float>(from[0] + fraction * dx), static_cast<float>(from[1] + fraction * dz)});
            next += spacing;
        }
        distance += length;
    }
    if (result.back() != points.back()) {
        result.push_back(points.back());
    }
    return result;
}
} // namespace

bool sculpt_terrain(TerrainSource& source, TerrainBrush const& brush) {
    if (brush.mode >= TerrainBrushMode::Paint) {
        throw std::invalid_argument("Choose a height or cutout brush for terrain geometry.");
    }
    validate_terrain(source);
    validate_brush(brush);
    auto next = source;
    if (!apply_dab(next, brush)) {
        return false;
    }
    if (brush.mode == TerrainBrushMode::Fill && std::ranges::none_of(next.cutout_cells, [](auto cell) { return cell != 0; })) {
        next.cutout_cells.clear();
    }
    validate_terrain(next);
    source = std::move(next);
    return true;
}

std::vector<TerrainStrokePoint> terrain_stroke_dabs(TerrainSource const& source, TerrainBrush const& brush,
                                                    std::span<TerrainStrokePoint const> points, std::span<std::size_t const> breaks) {
    validate_terrain(source);
    validate_brush(brush);
    if (points.empty() || points.size() > 4096U || !std::ranges::all_of(points, finite_point)) {
        throw std::invalid_argument("A terrain stroke requires 1 to 4096 finite path points.");
    }
    std::vector<TerrainStrokePoint> dabs;
    std::size_t                     start = 0;
    auto const                      append = [&](std::size_t end) {
        if (end <= start || end > points.size()) {
            throw std::invalid_argument("Invalid terrain stroke break.");
        }
        auto segment = stroke_dabs(brush, points.subspan(start, end - start));
        if (dabs.size() + segment.size() > maximum_stroke_dabs) {
            throw std::invalid_argument("The stroke requires too many dabs; split it into shorter strokes.");
        }
        dabs.insert(dabs.end(), segment.begin(), segment.end());
        start = end;
    };
    for (auto const end : breaks) {
        append(end);
    }
    append(points.size());
    std::size_t samples = 0;
    for (auto const& point : dabs) {
        auto dab = brush;
        dab.x_m = point[0];
        dab.z_m = point[1];
        samples += brush_bounds(source, dab).samples;
        if (samples > 64U * 1024U * 1024U) {
            throw std::invalid_argument("The stroke covers too many samples; split it into shorter strokes.");
        }
    }
    return dabs;
}

bool sculpt_terrain_stroke(TerrainSource& source, TerrainBrush const& brush, std::span<TerrainStrokePoint const> points,
                           std::span<std::size_t const> breaks) {
    if (brush.mode >= TerrainBrushMode::Paint) {
        throw std::invalid_argument("Choose a height or cutout brush for terrain geometry.");
    }
    auto const dabs = terrain_stroke_dabs(source, brush, points, breaks);
    auto       next = source;
    bool       changed = false;
    for (auto const& point : dabs) {
        auto dab = brush;
        dab.x_m = point[0];
        dab.z_m = point[1];
        changed |= apply_dab(next, dab);
    }
    if (changed) {
        if (brush.mode == TerrainBrushMode::Fill && std::ranges::none_of(next.cutout_cells, [](auto cell) { return cell != 0; })) {
            next.cutout_cells.clear();
        }
        validate_terrain(next);
        source = std::move(next);
    }
    return changed;
}

bool paint_terrain_stroke(PaintedMeshSurface& paint, TerrainSource const& source, TerrainBrush const& brush,
                          std::span<TerrainStrokePoint const> points, std::span<std::size_t const> breaks) {
    if (brush.mode != TerrainBrushMode::Paint && brush.mode != TerrainBrushMode::ErasePaint) {
        throw std::invalid_argument("Choose a paint or erase paint brush for terrain weights.");
    }
    if (!(brush.paint_strength >= 0.F && brush.paint_strength <= 1.F)) {
        throw std::invalid_argument("Terrain paint strength must be between zero and one.");
    }
    TerrainSource const grid{
        .columns = paint.columns, .rows = paint.rows, .width_m = source.width_m, .depth_m = source.depth_m, .heights = {}};
    auto const dabs = terrain_stroke_dabs(grid, brush, points, breaks);
    auto const count = static_cast<std::size_t>(grid.columns) * grid.rows;
    if (!paint.weights.empty() && paint.weights.size() != count) {
        throw std::invalid_argument("The paint mask does not match its grid.");
    }
    std::vector<float> work(count, 0.F);
    std::ranges::copy(paint.weights, work.begin());
    float const        amount = (brush.mode == TerrainBrushMode::Paint ? 255.F : -255.F) * brush.paint_strength;
    std::vector<float> coverage(count, 0.F);
    std::ranges::copy(paint.override_weights, coverage.begin());
    for (auto const& point : dabs) {
        auto dab = brush;
        dab.x_m = point[0];
        dab.z_m = point[1];
        auto const bounds = brush_bounds(grid, dab);
        if (!bounds.samples) {
            continue;
        }
        for (unsigned z = bounds.first_z; z <= bounds.end_z; ++z) {
            for (unsigned x = bounds.first_x; x <= bounds.end_x; ++x) {
                double const dx = (static_cast<double>(x) / (grid.columns - 1U) - .5) * grid.width_m - dab.x_m;
                double const dz = (static_cast<double>(z) / (grid.rows - 1U) - .5) * grid.depth_m - dab.z_m;
                auto const   distance2 = (dx * dx + dz * dz) / (static_cast<double>(brush.radius_m) * brush.radius_m);
                auto const   falloff = std::max(0.0, 1.0 - distance2);
                auto const   index = static_cast<std::size_t>(z) * grid.columns + x;
                auto const   influence = brush.paint_strength * static_cast<float>(falloff * falloff) * brush_mask_weight(brush, dx, dz);
                if (paint.slope_enabled && influence > 0.F) {
                    float const old_alpha = coverage[index] / 255.F;
                    float const new_alpha = old_alpha + influence * (1.F - old_alpha);
                    float const target = brush.mode == TerrainBrushMode::Paint ? 255.F : 0.F;
                    work[index] = new_alpha > 0.F ? (work[index] * old_alpha * (1.F - influence) + target * influence) / new_alpha : 0.F;
                    coverage[index] = 255.F * new_alpha;
                } else if (!paint.slope_enabled) {
                    work[index] += amount * static_cast<float>(falloff * falloff) * brush_mask_weight(brush, dx, dz);
                }
            }
        }
    }
    std::vector<std::uint8_t> weights(count);
    std::ranges::transform(work, weights.begin(),
                           [](float value) { return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.F, 255.F))); });
    if (std::ranges::none_of(weights, [](auto value) { return value != 0; })) {
        weights.clear();
    }
    std::vector<std::uint8_t> overrides;
    if (paint.slope_enabled) {
        overrides.resize(count);
        std::ranges::transform(coverage, overrides.begin(),
                               [](float v) { return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.F, 255.F))); });
        if (std::ranges::none_of(overrides, [](auto v) { return v != 0U; }))
            overrides.clear();
    }
    if (weights == paint.weights && overrides == paint.override_weights) {
        return false;
    }
    auto next = paint;
    next.weights = std::move(weights);
    next.override_weights = std::move(overrides);
    rebuild_painted_mesh_mask(next, &source);
    paint = std::move(next);
    return true;
}
} // namespace tajs::assets
