#pragma once

#include "engine/assets/mesh_storage.h"
#include <DirectXMath.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace tajs::assets {
struct MeshVertex {
    DirectX::XMFLOAT3 position{};
    DirectX::XMFLOAT3 normal{};
    DirectX::XMFLOAT2 uv{};
    DirectX::XMFLOAT4 tangent{};
    DirectX::XMFLOAT2 uv1{};
    DirectX::XMFLOAT4 color{1, 1, 1, 1};
};

static_assert(sizeof(MeshVertex) == 72U);
static_assert(offsetof(MeshVertex, color) == 56U);

struct MeshSkinInfluence {
    std::uint32_t joint = 0;
    float         weight = 0;
};

struct MeshSkinVertex {
    std::uint32_t first = 0, count = 0;
};

struct MeshMorphTarget {
    std::string name;
    // Empty streams mean a zero delta for the corresponding attribute.
    std::vector<DirectX::XMFLOAT3> positions, normals, tangents;
};

enum class MeshTopology : std::uint8_t { Points, Lines, Triangles };
enum class MeshShading : std::uint8_t { Surface, Unlit, SurfaceWithoutNormalMaps };

constexpr unsigned vertices_per_primitive(MeshTopology topology) {
    switch (topology) {
        case MeshTopology::Points:
            return 1U;
        case MeshTopology::Lines:
            return 2U;
        case MeshTopology::Triangles:
            return 3U;
    }
    return 0U;
}

struct MorphPose;
struct MeshAsset {
    MeshStream<MeshVertex>         vertices;
    MeshStream<std::uint32_t>      indices;
    DirectX::XMFLOAT3              min{}, max{};
    std::string                    source_mesh_name;
    std::size_t                    source_primitive_index = 0;
    bool                           source_name_unique = false;
    std::uint8_t                   texcoord_mask = 0;
    unsigned                       tangent_texcoord = 0;
    std::vector<MeshSkinVertex>    skin_vertices;
    std::vector<MeshSkinInfluence> skin_influences;
    std::vector<MeshMorphTarget>   morph_targets;
    bool                           recompute_deformed_normals = false;
    // Derived motion data, never authored or serialized. It has the same vertex
    // order as the current pose and uses the previous pose's mesh-local space.
    std::vector<DirectX::XMFLOAT3> previous_positions;
    std::weak_ptr<MeshAsset const> previous_pose_source;
    bool                           deformation_active = false;
    bool                           previous_pose_valid = false;
    MeshTopology                   topology = MeshTopology::Triangles;
    // Point/line lighting follows the source's authored normal/tangent streams.
    MeshShading                      shading = MeshShading::Surface;
    std::shared_ptr<MorphPose const> morph_pose{};
};

// Only the original immutable evaluation owns this recipe. Mesh copies can
// edit attributes freely without accidentally reusing another pose's weights.
struct MorphPose {
    std::weak_ptr<MeshAsset const>   evaluated;
    std::shared_ptr<MeshAsset const> bind;
    std::vector<float>               weights;
    std::vector<DirectX::XMFLOAT4X4> palette;
};
void record_morph_pose(std::shared_ptr<MeshAsset> const& evaluated, std::shared_ptr<MeshAsset const> const& bind,
                       std::span<float const> weights, std::span<DirectX::XMFLOAT4X4 const> palette);

class GeometryStaging {
public:
    void stage(MeshAsset& mesh);

private:
    std::weak_ptr<std::pmr::memory_resource> block_;
    std::size_t                              remaining_ = 0, inline_remaining_ = 4U << 20;
};

// Sum the mapped file extents held by these streams, counting each shared block once.
std::size_t staged_geometry_backing_bytes(std::span<std::shared_ptr<MeshAsset const> const> meshes);

void generate_tangents(MeshAsset& mesh);
void remap_mesh_deformation(MeshAsset& mesh, std::span<std::uint32_t const> source_vertices);
void validate_mesh_deformation(MeshAsset const& mesh);
MeshAsset deform_mesh(MeshAsset const& source, std::span<float const> morph_weights, std::span<DirectX::XMFLOAT4X4 const> joint_matrices,
                      MeshAsset const* previous_pose = nullptr, DirectX::XMFLOAT4X4 const* output_transform = nullptr);

// Merge bit-identical vertices, preserving seams, tangent frames, and primitive order.
std::shared_ptr<MeshAsset const> weld_mesh_vertices(MeshAsset const& source);
} // namespace tajs::assets
