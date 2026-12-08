#include "engine/assets/terrain.h"

#include <algorithm>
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
                bilinear(width, height, static_cast<float>(x) / static_cast<float>(result.columns - 1U),
                         static_cast<float>(z) / static_cast<float>(result.rows - 1U), sample);
        }
    }
    validate_terrain(result);
    return result;
}
} // namespace

void validate_terrain(TerrainSource const& source) {
    if (source.columns < 2U || source.rows < 2U || source.columns > 1025U || source.rows > 1025U ||
        (!source.heights.empty() && source.heights.size() != static_cast<std::size_t>(source.columns) * source.rows)) {
        throw std::invalid_argument("Terrain resolution must be 2 to 1025 samples per axis with a matching heightfield.");
    }
    auto const positive = [](float value, float maximum) { return std::isfinite(value) && value >= 0.001F && value <= maximum; };
    if (!positive(source.width_m, 100'000.0F) || !positive(source.depth_m, 100'000.0F) || !positive(source.height_scale_m, 100'000.0F) ||
        !positive(source.uv_tile_m, 100'000.0F) ||
        !std::ranges::all_of(source.heights, [](float value) { return std::isfinite(value) && std::abs(value) <= 10'000.0F; })) {
        throw std::invalid_argument("Terrain dimensions and heights must be finite and within supported scene ranges.");
    }
}

std::shared_ptr<MeshAsset const> build_terrain_mesh(TerrainSource const& source) {
    validate_terrain(source);
    auto mesh = std::make_shared<MeshAsset>();
    mesh->vertices.reserve(static_cast<std::size_t>(source.columns) * source.rows);
    mesh->indices.reserve(static_cast<std::size_t>(source.columns - 1U) * (source.rows - 1U) * 6U);
    float const step_x = source.width_m / static_cast<float>(source.columns - 1U);
    float const step_z = source.depth_m / static_cast<float>(source.rows - 1U);
    float       minimum = std::numeric_limits<float>::max();
    float       maximum = std::numeric_limits<float>::lowest();
    for (unsigned z = 0U; z < source.rows; ++z) {
        for (unsigned x = 0U; x < source.columns; ++x) {
            unsigned const left = x == 0U ? 0U : x - 1U;
            unsigned const right = std::min(x + 1U, source.columns - 1U);
            unsigned const top = z == 0U ? 0U : z - 1U;
            unsigned const bottom = std::min(z + 1U, source.rows - 1U);
            float const    dx =
                (height(source, right, z) - height(source, left, z)) * source.height_scale_m / (static_cast<float>(right - left) * step_x);
            float const dz =
                (height(source, x, bottom) - height(source, x, top)) * source.height_scale_m / (static_cast<float>(bottom - top) * step_z);
            float const normal_length = std::sqrt(dx * dx + dz * dz + 1.0F);
            float const tangent_length = std::sqrt(dx * dx + 1.0F);
            float const elevation = height(source, x, z) * source.height_scale_m;
            float const world_x = static_cast<float>(x) * step_x;
            float const world_z = static_cast<float>(z) * step_z;
            mesh->vertices.push_back({.position = {world_x - source.width_m * 0.5F, elevation, world_z - source.depth_m * 0.5F},
                                      .normal = {-dx / normal_length, 1.0F / normal_length, -dz / normal_length},
                                      .uv = {world_x / source.uv_tile_m, world_z / source.uv_tile_m},
                                      .tangent = {1.0F / tangent_length, dx / tangent_length, 0.0F, -1.0F},
                                      .uv1 = {static_cast<float>(x) / static_cast<float>(source.columns - 1U),
                                              static_cast<float>(z) / static_cast<float>(source.rows - 1U)}});
            minimum = std::min(minimum, elevation);
            maximum = std::max(maximum, elevation);
            if (x + 1U < source.columns && z + 1U < source.rows) {
                auto const a = z * source.columns + x;
                auto const b = a + 1U;
                auto const c = a + source.columns;
                auto const d = c + 1U;
                mesh->indices.insert(mesh->indices.end(), {a, c, b, b, c, d});
            }
        }
    }
    mesh->min = {-source.width_m * 0.5F, minimum, -source.depth_m * 0.5F};
    mesh->max = {source.width_m * 0.5F, maximum, source.depth_m * 0.5F};
    mesh->texcoord_mask = 3U;
    mesh->source_mesh_name = "Terrain";
    return mesh;
}

TerrainSource resize_terrain(TerrainSource const& source, unsigned columns, unsigned rows) {
    validate_terrain(source);
    TerrainSource result = source;
    result.columns = columns;
    result.rows = rows;
    result.heights.clear();
    validate_terrain(result);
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
        return 0.2126F * pixel[0] + 0.7152F * pixel[1] + 0.0722F * pixel[2];
    });
}

bool sculpt_terrain(TerrainSource& source, TerrainBrush const& brush) {
    validate_terrain(source);
    if (!std::isfinite(brush.x_m) || !std::isfinite(brush.z_m) || !std::isfinite(brush.radius_m) || brush.radius_m <= 0.0F ||
        !std::isfinite(brush.strength_m) || brush.strength_m < 0.0F || !std::isfinite(brush.target_height_m) ||
        brush.mode < TerrainBrushMode::Raise || brush.mode > TerrainBrushMode::Flatten) {
        throw std::invalid_argument("A terrain brush needs a finite center, positive radius, and nonnegative strength.");
    }
    auto const old = source;
    auto       next = source;
    if (next.heights.empty()) {
        next.heights.resize(static_cast<std::size_t>(source.columns) * source.rows);
    }
    bool changed = false;
    for (unsigned z = 0U; z < source.rows; ++z) {
        for (unsigned x = 0U; x < source.columns; ++x) {
            float const px = (static_cast<float>(x) / static_cast<float>(source.columns - 1U) - 0.5F) * source.width_m - brush.x_m;
            float const pz = (static_cast<float>(z) / static_cast<float>(source.rows - 1U) - 0.5F) * source.depth_m - brush.z_m;
            float const distance = std::sqrt(px * px + pz * pz) / brush.radius_m;
            if (distance >= 1.0F) {
                continue;
            }
            float const falloff = (1.0F - distance * distance) * (1.0F - distance * distance);
            float const before = height(old, x, z);
            float       after = before;
            if (brush.mode == TerrainBrushMode::Raise || brush.mode == TerrainBrushMode::Lower) {
                after += (brush.mode == TerrainBrushMode::Raise ? 1.0F : -1.0F) * falloff * brush.strength_m / source.height_scale_m;
            } else {
                float target = brush.target_height_m / source.height_scale_m;
                if (brush.mode == TerrainBrushMode::Smooth) {
                    target = 0.0F;
                    unsigned count = 0U;
                    for (unsigned row = z == 0U ? 0U : z - 1U; row <= std::min(z + 1U, source.rows - 1U); ++row) {
                        for (unsigned column = x == 0U ? 0U : x - 1U; column <= std::min(x + 1U, source.columns - 1U); ++column) {
                            target += height(old, column, row);
                            ++count;
                        }
                    }
                    target /= static_cast<float>(count);
                }
                float const maximum_delta = brush.strength_m * falloff / source.height_scale_m;
                after += std::clamp(target - before, -maximum_delta, maximum_delta);
            }
            next.heights[static_cast<std::size_t>(z) * source.columns + x] = after;
            changed |= after != before;
        }
    }
    if (changed) {
        validate_terrain(next);
        source = std::move(next);
    }
    return changed;
}
} // namespace tajs::assets
