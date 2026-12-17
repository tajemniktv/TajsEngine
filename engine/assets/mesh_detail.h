#pragma once

#include "engine/assets/mesh_asset.h"

#include <span>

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
    // Resident hierarchy trial. Ordinary clusters are independent exact leaves.
    unsigned parent = ~0U;
    float    refine_below_w = 0.F;
    // Only complete alternatives with independent caster ownership qualify.
    float shadow_error_m = 0.F;
};

struct ClusteredMesh {
    std::shared_ptr<MeshAsset const> mesh;
    std::vector<MeshCluster>         clusters;
    // Same corner order and bit-identical positions, only for opaque coverage.
    std::shared_ptr<std::vector<unsigned> const> position_indices{};
    // A placement's first page carries the coarser commands for its complete
    // forest. Local roots reference that suffix by index, regardless of LOD.
    unsigned page_parent = ~0U;
    unsigned forest_pages = 0;
    unsigned ancestor_count = 0;
};

// Indexed replacement forest, leaves first. Siblings form a contiguous
// run and switch together. Each parent encloses its full source subtree.
struct GeometryGroup {
    DirectX::XMFLOAT3 min{}, max{};
    float             error_m = 0;
    unsigned          parent = ~0U;
    unsigned          first_index = 0, index_count = 0;
};

struct VirtualGeometry {
    std::shared_ptr<MeshAsset const> mesh;
    std::vector<GeometryGroup>       groups;
    // Indexed by triangle in the combined stream. Simplified faces have no exact correspondence.
    std::vector<unsigned> source_triangles;
};

VirtualGeometry cook_virtual_geometry(std::shared_ptr<MeshAsset const> source);
// The single-parent GPU test requires nested bounds and monotone errors.
bool conservative_geometry_groups(std::span<GeometryGroup const> groups);
// Local-space clip W and D3D near half-space (clip Z). The default Z
// assumes no clipping. Empty residency means fully resident.
std::vector<unsigned> select_geometry_cut(VirtualGeometry const& geometry, DirectX::XMFLOAT4 const& clip_w, float pixels_per_unit,
                                          float error_pixels, std::span<unsigned char const> resident = {},
                                          DirectX::XMFLOAT4 clip_z = {0, 0, 0, 1});

bool static_mesh_candidate(MeshAsset const& mesh);
std::size_t mesh_geometry_bytes(MeshAsset const& mesh);
// The original mesh remains level zero even if no safe collapse exists.
StaticMeshLods build_static_mesh_lods(std::shared_ptr<MeshAsset const> source);
// One ordinary indexed mesh with contiguous, independently cullable ranges.
ClusteredMesh build_mesh_clusters(std::shared_ptr<MeshAsset const> source, std::vector<unsigned>* source_triangles = nullptr);
} // namespace tajs::assets
