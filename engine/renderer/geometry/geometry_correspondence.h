#pragma once

#include "engine/assets/terrain.h"
#include "engine/renderer/geometry/virtual_geometry.h"
#include "engine/scene/render_world.h"

#include <optional>

namespace tajs::renderer {
// Compare only within the same evaluated scene and pose publication.
// A page changes storage. It never changes ownership of a source triangle.
inline scene::EvaluatedSurfaceKey logical_surface(scene::EvaluatedSurfaceKey key) {
    key.page = 0;
    return key;
}

struct TriangleCorrespondence {
    scene::EvaluatedSurfaceKey surface;
    // Section-local before page or cluster reordering. A native mesh
    // maps this triangle to a face and corners when correspondence exists.
    std::optional<unsigned> source_triangle;
};

inline bool reduced_surface(scene::EvaluatedStaticMeshSection const& row) {
    // Partial pages report LOD 1 even when some children are exact.
    return (row.mesh_page ? !row.source_triangles : row.static_mesh_lod != 0) ||
           (row.terrain_lods && (row.terrain_lods->levels.empty() || row.mesh != row.terrain_lods->levels.front().mesh));
}

// Page remaps are validated at publication. A forced terminal may itself
// be simplified, so the end of the terminal cut is insufficient here.
inline bool has_proxy_triangles(scene::EvaluatedStaticMeshSection const& row) {
    if (reduced_surface(row))
        return true;
    if (row.source_triangles)
        return !row.source_triangles->empty() && row.source_triangles->back() == ~0U;
    if (!row.mesh_clusters || !row.mesh)
        return false;
    auto const count = static_cast<unsigned>(row.mesh->indices.size());
    return terminal_indices(row.mesh_clusters.get(), count) < count;
}

inline unsigned exact_triangle_prefix(scene::EvaluatedStaticMeshSection const& row) {
    if (!row.mesh || row.mesh->topology != assets::MeshTopology::Triangles || reduced_surface(row))
        return 0;
    if (row.source_triangles) {
        auto const& triangles = *row.source_triangles;
        return static_cast<unsigned>(std::ranges::partition_point(triangles, [](unsigned triangle) { return triangle != ~0U; }) -
                                     triangles.begin());
    }
    return terminal_indices(row.mesh_clusters.get(), static_cast<unsigned>(row.mesh->indices.size())) / 3;
}

inline TriangleCorrespondence triangle_correspondence(scene::EvaluatedStaticMeshSection const& row, unsigned local) {
    if (!row.mesh || row.mesh->topology != assets::MeshTopology::Triangles || local >= row.mesh->indices.size() / 3)
        throw std::out_of_range("Triangle outside published mesh.");
    TriangleCorrespondence result{logical_surface(row.surface_key()), std::nullopt};
    if (reduced_surface(row))
        return result;
    if (row.source_triangles) {
        auto const triangle = row.source_triangles->at(local);
        if (triangle != ~0U)
            result.source_triangle = triangle;
    } else if (local < exact_triangle_prefix(row))
        result.source_triangle = local;
    return result;
}
} // namespace tajs::renderer
