#pragma once

#include "engine/scene/render_world.h"

namespace tajs::renderer {
struct TerrainLodStatus {
    unsigned      chunks = 0;
    unsigned      coarsened_chunks = 0;
    std::uint64_t full_resolution_triangles = 0;
    std::uint64_t rendered_triangles = 0;
};

struct TerrainLodSelection {
    std::vector<unsigned> levels;
    TerrainLodStatus      status;
};

// Bounds displacement in display pixels using the actual projection and affine
// placement, including the perspective denominator's depth variation.
double terrain_projected_error(scene::EvaluatedStaticMeshSection const& section, scene::Camera const& camera, unsigned width,
                               unsigned height, float local_error_m);
double mesh_projected_error(scene::EvaluatedStaticMeshSection const& section, scene::Camera const& camera, unsigned width, unsigned height,
                            float local_error_m, float turn_radians = 0.F);
// World-space bound for every point in the box rotating about the eye.
scene::Bounds turn_bounds(scene::Bounds box, scene::Camera const& camera, float turn_radians, float translation_m = 0.F);
TerrainLodSelection select_terrain_lods(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width,
                                        unsigned height, bool full_resolution = false);
void apply_terrain_lods(scene::RenderWorldSnapshot& world, std::span<unsigned const> levels);
} // namespace tajs::renderer
