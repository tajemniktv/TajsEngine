#pragma once

#include "engine/assets/mesh_asset.h"

#include <array>
#include <cstdint>

namespace tajs::assets {
// Source indices are zero-based within one import revision. A point index
// identifies connectivity, even when two positions have identical values.
inline constexpr std::uint32_t missing_mesh_attribute = UINT32_MAX;

struct CanonicalPoint {
    DirectX::XMFLOAT3 position{};
    std::uint32_t     source_point = 0;
};

struct CanonicalCorner {
    std::uint32_t     point = 0;
    std::uint32_t     source_uv = missing_mesh_attribute;
    std::uint32_t     source_normal = missing_mesh_attribute;
    DirectX::XMFLOAT3 normal{};
    DirectX::XMFLOAT2 source_uv_value{}, uv{}, uv1{};
};

struct CanonicalFace {
    std::uint32_t first_corner = 0, corner_count = 0;
    std::uint32_t source_face = 0, smoothing = 0, section = 0;
};

struct CanonicalTriangle {
    std::uint32_t                face = 0;
    std::array<std::uint32_t, 3> corners{};
};

// Same order as the mesh's primitive list. The owning primitive binds
// the section to a material slot. Triangle corners use native winding,
// while each face's contiguous corner range preserves input order.
struct CanonicalSection {
    std::uint32_t first_triangle = 0, triangle_count = 0;
    std::uint32_t texcoord_mask = 0, tangent_texcoord = 0;
};

// In an indexed section a vertex index identifies a point. Each occurrence
// in a triangle names a corner. Preserve the source boundary order and the
// permutation needed to draw it in native space.
enum class FrameGeneration { Mikk, MikkWithFallback, Accumulated };

struct CanonicalIndexedSection {
    std::shared_ptr<MeshAsset const> source;
    bool                             has_normals = false, has_tangents = false, has_colors = false;
    bool                             reverse_winding = false;
    FrameGeneration                  frames = FrameGeneration::Mikk;
};

// Optional topology for indexed attributes split at charts or material seams.
// Point IDs are shared across sections. Triangles follow the section draw order.
struct IndexedBoundaries {
    std::uint32_t                  point_count = 0;
    std::vector<std::uint32_t>     corner_points;
    std::vector<CanonicalFace>     faces;
    std::vector<CanonicalTriangle> triangles;
};

struct CanonicalMesh {
    std::vector<CanonicalPoint>    points;
    std::vector<CanonicalCorner>   corners;
    std::vector<CanonicalFace>     faces;
    std::vector<CanonicalTriangle> triangles;
    std::vector<CanonicalSection>  sections;
    // Alternative compact representation for disjoint indexed sections.
    std::vector<CanonicalIndexedSection> indexed;
    IndexedBoundaries                    boundaries{};
};

struct StaticMeshAsset;
void validate_mesh_streams(MeshAsset const& mesh, bool allow_terrain_cutouts = false);
std::size_t repair_unassigned_tangents(MeshAsset& mesh);
void validate_canonical_mesh(CanonicalMesh const& mesh);
void validate_canonical_product(StaticMeshAsset const& asset);
// Offline verification, including attributes generated during the build.
void verify_mesh_derivation(StaticMeshAsset const& asset);
MeshAsset build_mesh_section(CanonicalMesh const& mesh, std::size_t section);
// Section-local exact triangle to mesh-wide face and corners in native winding.
CanonicalTriangle canonical_triangle(CanonicalMesh const& mesh, std::size_t section, std::size_t triangle);
struct MeshElementCounts {
    std::size_t points = 0, faces = 0, corners = 0;
};
MeshElementCounts mesh_element_counts(CanonicalMesh const& mesh);

// Editing adjacency is transient. Each use starts at a face corner and
// ends at its successor. A shared or nonmanifold edge keeps every use.
struct EdgeUse {
    std::uint32_t face, corner;
};
struct MeshEdge {
    std::uint32_t        first_point, second_point;
    std::vector<EdgeUse> uses;
};
std::vector<MeshEdge> build_mesh_edges(CanonicalMesh const& mesh);
} // namespace tajs::assets
