#pragma once

#include "engine/assets/mesh_asset.h"

namespace tajs::assets {
struct StaticMeshLevel {
    std::shared_ptr<MeshAsset const> mesh;
    // Absolute position/attribute error estimate relative to the source.
    // This is a simplification metric, not a certified Hausdorff distance.
    float error_m = 0;
};

struct StaticMeshLods {
    std::vector<StaticMeshLevel> levels;
};

struct MeshCluster {
    DirectX::XMFLOAT3 min{}, max{};
    unsigned          first_index = 0;
    unsigned          index_count = 0;
    unsigned          vertex_count = 0;
};

struct ClusteredMesh {
    std::shared_ptr<MeshAsset const> mesh;
    std::vector<MeshCluster>         clusters;
};

bool static_mesh_candidate(MeshAsset const& mesh);
std::size_t mesh_geometry_bytes(MeshAsset const& mesh);
// The original mesh remains level zero even if no safe collapse exists.
StaticMeshLods build_static_mesh_lods(std::shared_ptr<MeshAsset const> source);
// One ordinary indexed mesh with contiguous, independently cullable ranges.
ClusteredMesh build_mesh_clusters(std::shared_ptr<MeshAsset const> source, std::vector<unsigned>* source_triangles = nullptr);
} // namespace tajs::assets
