#include "engine/assets/procedural_sky.h"
#include "engine/assets/terrain.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace tajs;

void require(bool result, char const* message) {
    if (!result) {
        throw std::runtime_error(message);
    }
}

void rejects(auto&& operation, char const* message) {
    try {
        operation();
    } catch (std::invalid_argument const&) {
        return;
    }
    throw std::runtime_error(message);
}

float plane(float x, float z) { return 2.0F * x + 3.0F * z; }

void geometry() {
    assets::TerrainSource source{
        .columns = 5U, .rows = 7U, .width_m = 8.0F, .depth_m = 12.0F, .height_scale_m = 2.0F, .uv_tile_m = 4.0F, .heights = {}};
    for (unsigned z = 0U; z < source.rows; ++z) {
        for (unsigned x = 0U; x < source.columns; ++x) {
            source.heights.push_back(plane(static_cast<float>(x) * 2.0F - 4.0F, static_cast<float>(z) * 2.0F - 6.0F) /
                                     source.height_scale_m);
        }
    }
    auto const verify = [](assets::TerrainSource const& terrain) {
        auto const mesh = assets::build_terrain_mesh(terrain);
        require(mesh->vertices.size() == static_cast<std::size_t>(terrain.columns) * terrain.rows &&
                    mesh->indices.size() == static_cast<std::size_t>(terrain.columns - 1U) * (terrain.rows - 1U) * 6U,
                "Terrain topology must have one sample per grid vertex and two triangles per cell.");
        for (auto const& vertex : mesh->vertices) {
            require(std::abs(vertex.position.y - plane(vertex.position.x, vertex.position.z)) < 1e-5F,
                    "Bilinear terrain resampling must preserve an independently specified plane.");
            float const length = std::sqrt(14.0F);
            require(std::abs(vertex.normal.x + 2.0F / length) < 1e-5F && std::abs(vertex.normal.y - 1.0F / length) < 1e-5F &&
                        std::abs(vertex.normal.z + 3.0F / length) < 1e-5F,
                    "Terrain normals must match the analytic plane, including outer boundaries.");
            require(std::abs(vertex.normal.x * vertex.tangent.x + vertex.normal.y * vertex.tangent.y + vertex.normal.z * vertex.tangent.z) <
                            1e-5F &&
                        vertex.tangent.w == -1.0F,
                    "Terrain tangents must be orthogonal and follow UV0's increasing world-X/world-Z axes.");
            require(vertex.position.y >= mesh->min.y - 1e-5F && vertex.position.y <= mesh->max.y + 1e-5F && vertex.uv1.x >= 0.0F &&
                        vertex.uv1.x <= 1.0F && vertex.uv1.y >= 0.0F && vertex.uv1.y <= 1.0F,
                    "Generated bounds and UV1 must contain every terrain sample.");
        }
        for (std::size_t corner = 0U; corner < mesh->indices.size(); corner += 3U) {
            auto const& a = mesh->vertices.at(mesh->indices[corner]).position;
            auto const& b = mesh->vertices.at(mesh->indices[corner + 1U]).position;
            auto const& c = mesh->vertices.at(mesh->indices[corner + 2U]).position;
            require((b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z) > 0.0F,
                    "Every terrain triangle must retain upward winding with no degenerate grid seams.");
        }
    };
    verify(source);
    verify(assets::resize_terrain(source, 13U, 11U));
    auto invalid = source;
    invalid.heights.front() = std::numeric_limits<float>::infinity();
    rejects([&] { static_cast<void>(assets::build_terrain_mesh(invalid)); }, "Nonfinite authored heights must be rejected.");
}

void brushes_and_samples() {
    assets::TerrainSource source{
        .columns = 9U, .rows = 9U, .width_m = 8.0F, .depth_m = 8.0F, .height_scale_m = 2.0F, .uv_tile_m = 2.0F, .heights = {}};
    assets::TerrainBrush brush{.mode = assets::TerrainBrushMode::Raise, .radius_m = 2.0F, .strength_m = 1.0F};
    require(assets::sculpt_terrain(source, brush), "A centered raise stroke must change a flat terrain.");
    auto const center = 4U * source.columns + 4U;
    require(source.heights[center] == .5F && source.heights.front() == 0.0F && source.heights[center + 2U] == 0.0F,
            "Brush strength must be world meters with compact support at its radius.");
    require(source.heights[center + 1U] == source.heights[center - 1U] &&
                source.heights[center + source.columns] == source.heights[center - source.columns],
            "Sculpting must have radial symmetry independent of iteration order.");
    auto const raised = source;
    brush.mode = assets::TerrainBrushMode::Smooth;
    require(assets::sculpt_terrain(source, brush) && source.heights[center] < raised.heights[center] &&
                source.heights[center + 1U] == source.heights[center - 1U],
            "Smoothing must use the prior field rather than feed directional in-place changes into neighbors.");
    source = raised;
    brush.mode = assets::TerrainBrushMode::Lower;
    require(assets::sculpt_terrain(source, brush) && std::ranges::all_of(source.heights, [](float h) { return h == 0.0F; }),
            "Matched raise and lower strokes must restore the original flat heightfield.");
    brush.mode = assets::TerrainBrushMode::Flatten;
    brush.target_height_m = -.5F;
    require(assets::sculpt_terrain(source, brush) && source.heights[center] == -.25F,
            "Flatten must support an authored target below the terrain origin.");
    auto const before = source;
    brush.radius_m = 0.0F;
    rejects([&] { static_cast<void>(assets::sculpt_terrain(source, brush)); }, "Zero-radius strokes must fail.");
    require(source == before, "A rejected stroke must leave the source heightfield unchanged.");

    core::LinearImage const image{
        .width = 2U, .height = 2U, .pixels = {0, 0, 0, 1, 1.F / 65535.F, 1.F / 65535.F, 1.F / 65535.F, 1, .5F, .5F, .5F, 1, 1, 1, 1, 1}};
    auto const imported = assets::terrain_from_heightmap(source, image);
    require(std::abs(imported.heights[8U] - 1.F / 65535.F) < 1e-10F && imported.heights.front() == 0.0F && imported.heights.back() == 1.0F,
            "Height imports must retain numeric precision, image orientation and endpoint values.");
    core::RgbaImage const bytes{.width = 1U, .height = 1U, .pixels = {128U, 128U, 128U, 255U}};
    auto const            raw = assets::terrain_from_heightmap(source, bytes);
    require(std::abs(raw.heights.front() - 128.F / 255.F) < 1e-6F,
            "Heightmap samples are data; an sRGB transfer curve would alter authored elevations.");
}

void atmosphere() {
    assets::ProceduralSkyParameters parameters{.width = 64U, .height = 32U};
    assets::ProceduralSkySun        sun{.direction = {0, 1, 0}, .color = {1, 1, 1}, .illuminance = 3.0F};
    auto const                      image = assets::bake_procedural_sky(parameters, sun);
    require(image.width == 64U && image.height == 32U && image.pixels.size() == 64U * 32U * 4U,
            "Sky output must be a complete top-down linear RGBA lat-long image.");
    require(image.pixels[2U] > image.pixels[0U] && image.pixels[0U] > 0.0F,
            "A daylight zenith must show the stronger blue Rayleigh response.");
    sun.illuminance = 6.0F;
    auto const brighter = assets::bake_procedural_sky(parameters, sun);
    for (std::size_t i = 0U; i < image.pixels.size(); ++i) {
        float const expected = i % 4U == 3U ? 1.0F : image.pixels[i] * 2.0F;
        require(std::isfinite(brighter.pixels[i]) && brighter.pixels[i] >= 0.0F &&
                    std::abs(brighter.pixels[i] - expected) < 1e-6F * std::max(1.0F, expected),
                "Single scattering must remain finite, nonnegative and linear in source illumination.");
    }
    sun.illuminance = 0.0F;
    auto const night = assets::bake_procedural_sky(parameters, sun);
    for (std::size_t i = 0U; i < night.pixels.size(); ++i) {
        require(night.pixels[i] == (i % 4U == 3U ? 1.0F : 0.0F), "Disabling the active sun must remove its sky illumination.");
    }
    parameters.rayleigh_density = parameters.mie_density = 0.0F;
    parameters.ground_albedo = {0, 0, 0};
    sun.illuminance = 3.0F;
    auto const vacuum = assets::bake_procedural_sky(parameters, sun);
    for (std::size_t i = 0U; i < vacuum.pixels.size(); ++i) {
        require(vacuum.pixels[i] == (i % 4U == 3U ? 1.0F : 0.0F),
                "An empty atmosphere with black ground must emit no extra solar disc or duplicate direct sun.");
    }
    parameters.mie_anisotropy = 1.0F;
    rejects([&] { static_cast<void>(assets::bake_procedural_sky(parameters, sun)); },
            "Singular aerosol parameters must be rejected before generation.");
}
} // namespace

int main() {
    try {
        geometry();
        brushes_and_samples();
        atmosphere();
        std::cout << "Terrain topology, analytic normals, height resampling, brush invariants and sky radiometry passed.\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
