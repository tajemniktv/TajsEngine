#pragma once

#include "engine/assets/mesh_detail.h"
#include "engine/assets/terrain.h"
#include "engine/scene/cloth.h"
#include "engine/scene/particles.h"
#include "engine/scene/render_world.h"

#include <string_view>

namespace tajs::renderer {
// Describe the evaluated representation. Exactness concerns intersections
// against its source triangles, independent of BSDF and shadow accuracy.
struct GeometryContract {
    std::string_view producer, topology, bounds, lifetime, surface;
    bool             raster, exact_rays, camera_detail;
    std::string_view limitation, ray_query;
    bool operator==(GeometryContract const&) const = default;
};

inline std::string_view geometry_surface(scene::EvaluatedStaticMeshSection const& row) {
    auto const& material = row.material;
    if (material.hair)
        return "hair";
    if (material.null_interface)
        return "null_interface";
    if (material.medium_interface)
        return "medium";
    if (material.alpha_blend)
        return "ordered";
    if (material.transmission > 0 || material.diffuse_transmission > 0 || material.interface_ior > 0)
        return "transmission";
    return material.alpha_cutoff > 0 ? "masked" : "opaque";
}

inline bool requires_exact_surface(scene::EvaluatedStaticMeshSection const& row) { return geometry_surface(row) != "opaque"; }

inline GeometryContract geometry_contract(scene::EvaluatedStaticMeshSection const& row) {
    if (!row.mesh)
        return {"missing",    "none", "none", "none", geometry_surface(row), false, false, false, "No evaluated mesh available.",
                "unsupported"};

    auto const&      mesh = *row.mesh;
    bool const       triangles = mesh.topology == assets::MeshTopology::Triangles;
    GeometryContract result{"rigid",
                            triangles                                      ? "triangles"
                            : mesh.topology == assets::MeshTopology::Lines ? "lines"
                                                                           : "points",
                            "transformed_mesh",
                            "mesh_revision",
                            geometry_surface(row),
                            row.readers.camera,
                            true,
                            row.readers.camera && !row.terrain_lods && !row.static_mesh_lod && !requires_exact_surface(row) &&
                                assets::static_mesh_candidate(mesh),
                            {},
                            "exact"};
    bool             proxy = row.static_mesh_lod || (row.mesh_page && !row.source_triangles);
    if (row.terrain_lods) {
        result.producer = "terrain_chunk";
        result.bounds = "chunk";
        result.lifetime = "terrain_revision";
        auto const& levels = row.terrain_lods->levels;
        proxy |= levels.empty() || levels.front().mesh != row.mesh;
    } else if (row.primitive == scene::cloth_primitive) {
        result.producer = "cloth";
        result.bounds = "posed_mesh";
        result.lifetime = "simulation_step";
    } else if (row.primitive & scene::ParticleBatch::primitive_tag) {
        result.producer = "particles";
        result.lifetime = "simulation_step";
    } else if (row.displaced || row.material.displacement_steps > 0) {
        result.producer = "displaced";
        if (row.displaced)
            result.bounds = "tessellated_mesh";
        result.lifetime = "displacement_revision";
    } else if (row.foliage_owner) {
        result.producer = "foliage";
        result.lifetime = "placement_revision";
    } else if (mesh.deformation_active || mesh.morph_pose || !mesh.morph_targets.empty() || !mesh.skin_vertices.empty() ||
               !mesh.skin_influences.empty() || !mesh.previous_positions.empty()) {
        result.producer = "deformed";
        result.bounds = "posed_mesh";
        result.lifetime = "pose_revision";
    }

    if (!triangles || !row.readers.rays) {
        result.exact_rays = false;
        result.ray_query = "unsupported";
        result.limitation = triangles ? "This representation excludes ray readers." : "Ray queries require triangles.";
    } else if (row.material.displacement_steps > 0) {
        result.exact_rays = false;
        result.ray_query = "unsupported";
        result.limitation = "Displacement unavailable. Rays intersect the original mesh.";
    } else if (proxy) {
        result.exact_rays = false;
        result.ray_query = "proxy";
        result.limitation = "Exact ray queries require source detail.";
    }
    return result;
}

inline GeometryContract generated_particle_contract(scene::EvaluatedStaticMeshSection const& prototype) {
    auto result = geometry_contract(prototype);
    result.producer = "particles";
    result.bounds = "emitter_envelope";
    result.lifetime = "simulation_step";
    result.camera_detail = false;
    if (result.exact_rays) {
        result.exact_rays = false;
        result.ray_query = "materialize";
        result.limitation = "Expand particle instances before ray queries.";
    }
    return result;
}
} // namespace tajs::renderer
