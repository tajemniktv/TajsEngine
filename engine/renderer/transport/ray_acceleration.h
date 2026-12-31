#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/scene/ray_settings.h"

#include <array>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <unordered_map>
#include <utility>

namespace tajs::renderer {
inline constexpr std::uint32_t ray_bvh_leaf_flag = 0x8000'0000;

struct RayBvhNode {
    DirectX::XMFLOAT3 minimum;
    std::uint32_t     left_or_first;
    DirectX::XMFLOAT3 maximum;
    std::uint32_t     right_or_count;
};

static_assert(sizeof(RayBvhNode) == 32);

// Keep in sync with the structured-buffer layouts used by Slang.
struct RayGeometryTriangle {
    DirectX::XMFLOAT3 a;
    std::uint32_t     source_triangle;
    DirectX::XMFLOAT3 b;
    std::uint32_t     normal_a;
    DirectX::XMFLOAT3 c;
    std::uint32_t     normal_b;
    DirectX::XMFLOAT2 uv0_a, uv0_b, uv0_c;
    DirectX::XMFLOAT2 uv1_a, uv1_b, uv1_c;
    std::uint32_t     normal_c;
    DirectX::XMFLOAT4 color_a, color_b, color_c;
    DirectX::XMFLOAT3 previous_a, previous_b, previous_c;
    std::uint32_t     tangent_a, tangent_b, tangent_c;
};

struct RayGpuInstance {
    DirectX::XMFLOAT4X4 world_to_local;
    std::uint32_t       blas_root;
    std::int32_t        orientation_sign;
    std::uint32_t       casts_shadows = 1;
    std::uint32_t       deformed = 0;
};

static_assert(sizeof(RayGeometryTriangle) == 196);
constexpr std::size_t ray_vertex_stride = offsetof(RayGeometryTriangle, uv0_a);
constexpr std::size_t ray_attribute_stride = sizeof(RayGeometryTriangle) - ray_vertex_stride;
static_assert(ray_vertex_stride == 48 && ray_attribute_stride == 148);
static_assert(offsetof(RayGeometryTriangle, uv0_a) == 48);
static_assert(offsetof(RayGeometryTriangle, uv1_a) == 72);
static_assert(offsetof(RayGeometryTriangle, normal_c) == 96);
static_assert(offsetof(RayGeometryTriangle, color_a) == 100);
static_assert(offsetof(RayGeometryTriangle, previous_a) == 148);
static_assert(offsetof(RayGeometryTriangle, previous_b) == 160);
static_assert(offsetof(RayGeometryTriangle, previous_c) == 172);
static_assert(offsetof(RayGeometryTriangle, tangent_a) == 184);
static_assert(offsetof(RayGeometryTriangle, tangent_b) == 188);
static_assert(offsetof(RayGeometryTriangle, tangent_c) == 192);
static_assert(sizeof(RayGpuInstance) == 80);
static_assert(offsetof(RayGpuInstance, blas_root) == 64);
static_assert(offsetof(RayGpuInstance, casts_shadows) == 72);
static_assert(offsetof(RayGpuInstance, deformed) == 76);

class RayBlas {
public:
    [[nodiscard]] std::span<RayBvhNode const> nodes() const { return nodes_; }
    [[nodiscard]] auto triangles() const {
        return std::views::iota(std::size_t{}, triangle_count()) | std::views::transform([this](auto index) { return triangle(index); });
    }
    [[nodiscard]] std::size_t triangle_count() const { return leaf_order_.size(); }
    [[nodiscard]] std::span<std::uint32_t const> source_triangles() const { return leaf_order_; }
    [[nodiscard]] std::size_t triangle_order_bytes() const { return source_triangles().size_bytes(); }
    [[nodiscard]] assets::MeshAsset const& source() const { return *source_; }
    [[nodiscard]] RayGeometryTriangle triangle(std::size_t index) const;
    [[nodiscard]] std::array<DirectX::XMFLOAT3, 3> positions(std::size_t index) const;
    [[nodiscard]] scene::RayBuildMethod build_method() const { return build_method_; }
    // Called on the immutable BLAS of the previous pose. A null result requests a rebuild.
    [[nodiscard]] std::shared_ptr<RayBlas const> try_refit(assets::MeshAsset const& pose) const;
    [[nodiscard]] std::shared_ptr<RayBlas const> try_refit(std::shared_ptr<assets::MeshAsset const> pose) const;
    [[nodiscard]] unsigned refit_count() const { return refits_; }
    static constexpr unsigned max_refits = 16;

private:
    friend std::shared_ptr<RayBlas const>    build_ray_blas(std::shared_ptr<assets::MeshAsset const>, scene::RayBuildMethod);
    std::shared_ptr<assets::MeshAsset const> source_;
    std::vector<RayBvhNode>                  nodes_;
    std::vector<std::uint32_t>               leaf_order_;
    bool                                     has_previous_pose_ = false;
    double                                   original_cost_ = 0.0;
    scene::RayBuildMethod                    build_method_ = scene::RayBuildSettings{}.build;
    unsigned                                 refits_ = 0;
};

// Scene readers share the indexed immutable source. The span overload takes a
// snapshot for callers that do not already own a MeshAsset.
std::shared_ptr<RayBlas const> build_ray_blas(std::shared_ptr<assets::MeshAsset const> source,
                                              scene::RayBuildMethod                    method = scene::RayBuildSettings{}.build);
std::shared_ptr<RayBlas const> build_ray_blas(std::span<assets::MeshVertex const> vertices, std::span<std::uint32_t const> indices,
                                              std::span<DirectX::XMFLOAT3 const> previous_positions = {},
                                              scene::RayBuildMethod              method = scene::RayBuildSettings{}.build);

struct RayInstanceInput {
    // A ray participant without triangles (e.g. a line) has no BLAS and cannot certify coverage.
    std::shared_ptr<RayBlas const> blas;
    DirectX::XMFLOAT4X4            local_to_world{};
    std::uint64_t                  key = 0; // Optional stable entity identity for detecting order changes.
    bool                           casts_shadows = true;
    bool                           deformed = false; // Use the separate pose atlas.
    bool                           animated = false; // Also true for animated meshes in a unified atlas.
    bool                           detail_page = false;
};

// An immutable layout of mesh data. Absolute offsets in the packed buffers are
// independent of instance order and are resolved when a view builds its placements.
class PackedRayGeometry {
public:
    explicit PackedRayGeometry(std::span<std::shared_ptr<RayBlas const> const> meshes);
    struct Replacement {
        unsigned                       slot;
        std::shared_ptr<RayBlas const> mesh;
    };
    PackedRayGeometry(PackedRayGeometry const& source, std::span<Replacement const> replacements);
    [[nodiscard]] unsigned first_triangle(unsigned slot) const;
    [[nodiscard]] unsigned first_triangle(RayBlas const& mesh) const { return first_triangle(roots_.at(&mesh).slot); }

    [[nodiscard]] bool contains(RayBlas const& mesh) const { return roots_.contains(&mesh); }
    [[nodiscard]] std::uint32_t root(RayBlas const& mesh) const { return roots_.at(&mesh).node; }
    [[nodiscard]] std::uint32_t mesh_slot(RayBlas const& mesh) const { return roots_.at(&mesh).slot; }
    [[nodiscard]] std::span<std::shared_ptr<RayBlas const> const> meshes() const { return meshes_; }
    [[nodiscard]] std::span<RayBvhNode const> nodes() const { return nodes_; }
    [[nodiscard]] std::size_t triangle_count() const { return triangle_count_; }
    [[nodiscard]] std::size_t triangle_bytes() const { return triangle_count_ * sizeof(RayGeometryTriangle); }
    [[nodiscard]] std::size_t triangle_directory_bytes() const { return first_triangles_.size() * sizeof(std::uint32_t); }
    [[nodiscard]] RayGeometryTriangle triangle(std::size_t index) const;
    [[nodiscard]] auto triangles() const {
        return std::views::iota(std::size_t{}, triangle_count()) | std::views::transform([this](auto index) { return triangle(index); });
    }

private:
    std::vector<std::shared_ptr<RayBlas const>> meshes_;
    struct MeshRoot {
        std::uint32_t node, slot;
    };
    std::unordered_map<RayBlas const*, MeshRoot> roots_;
    std::vector<RayBvhNode>                      nodes_;
    std::vector<std::uint32_t>                   first_triangles_;
    std::size_t                                  triangle_count_{};
};

struct RayAccelerationUpdate {
    bool blas_changed = false;
    bool tlas_rebuilt = false;
    bool tlas_refitted = false;
    bool instances_changed = false;
    bool quality_rebuilt = false;
};

struct RayQuery {
    DirectX::XMFLOAT3 origin;
    DirectX::XMFLOAT3 direction;
    float             minimum = 0;
    float             maximum = std::numeric_limits<float>::max();

    // Unknown or invalid bounds cannot rule out coverage.
    [[nodiscard]] bool may_intersect(DirectX::XMFLOAT3 minimum_corner, DirectX::XMFLOAT3 maximum_corner) const;
};

struct RayHit {
    std::uint32_t     instance;
    std::uint32_t     triangle;
    float             distance;
    DirectX::XMFLOAT2 barycentrics;
    bool              front_face = false; // Mesh-space winding before instance mirroring.
};

class RayAcceleration {
public:
    class Transaction;
    // The GPU path supplies the device atlas. Standalone CPU queries pack just the referenced meshes.
    // A ratio of zero disables quality rebuilds. Otherwise compare normalized
    // traversal cost to the last full TLAS build, with a threshold of at least one.
    RayAccelerationUpdate set_instances(std::span<RayInstanceInput const> inputs, std::shared_ptr<PackedRayGeometry const> geometry = {},
                                        std::shared_ptr<PackedRayGeometry const> poses = {},
                                        scene::RayBuildMethod                    tlas_method = scene::RayBuildSettings{}.instance_build,
                                        float rebuild_ratio = 0.F, Transaction* transaction = nullptr);

    [[nodiscard]] std::span<RayBvhNode const> blas_nodes(bool deformed = false) const {
        auto const& atlas = deformed ? poses_ : geometry_;
        return atlas ? atlas->nodes() : std::span<RayBvhNode const>{};
    }
    [[nodiscard]] std::span<RayBvhNode const> tlas_nodes() const { return tlas_nodes_; }
    [[nodiscard]] PackedRayGeometry const* atlas(bool deformed = false) const { return (deformed ? poses_ : geometry_).get(); }
    [[nodiscard]] auto triangles(bool deformed = false) const {
        auto const* packed = atlas(deformed);
        return std::views::iota(std::size_t{}, packed ? packed->triangle_count() : 0U) |
               std::views::transform([packed](auto index) { return packed->triangle(index); });
    }
    [[nodiscard]] RayGeometryTriangle triangle(RayHit const& hit) const {
        auto const& instance = sources_[hit.instance];
        auto const& blas = *instance.blas;
        return blas.triangle(hit.triangle - atlas(instance.deformed)->first_triangle(blas));
    }
    [[nodiscard]] std::span<RayGpuInstance const> instances() const { return instances_; }
    [[nodiscard]] bool has_blas(std::size_t row) const { return sources_[row].blas != nullptr; }

    // Geometry-only queries. Surface evaluation, sidedness and cutout are supplied by the consumer.
    [[nodiscard]] std::optional<RayHit> trace_nearest(RayQuery const& ray) const;
    [[nodiscard]] bool trace_any(RayQuery const& ray) const;
    // Invoked synchronously. Rejecting a candidate leaves the full interval open.
    using HitFilter = std::function<bool(RayHit const&)>;
    [[nodiscard]] bool trace_any(RayQuery const& ray, HitFilter const& accept) const;

private:
    [[nodiscard]] std::optional<RayHit> trace(RayQuery const& ray, bool first_hit, HitFilter const* accept = nullptr) const;
    void swap_instance_rows(RayAcceleration& other) noexcept;

    struct TlasNodeInfo {
        double        subtree_cost = 0.0;
        std::uint32_t parent = std::numeric_limits<std::uint32_t>::max();
        std::uint32_t refit_slot = 0;
    };

    std::vector<RayInstanceInput>            sources_;
    std::shared_ptr<PackedRayGeometry const> geometry_;
    std::shared_ptr<PackedRayGeometry const> poses_;
    std::vector<RayBvhNode>                  tlas_nodes_;
    std::vector<RayGpuInstance>              instances_;
    std::vector<TlasNodeInfo>                tlas_info_;
    std::vector<std::uint32_t>               tlas_leaves_;
    scene::RayBuildMethod                    tlas_method_ = scene::RayBuildSettings{}.instance_build;
    double                                   tlas_build_cost_ = 0.0;
};

// A staged refit journals overwritten rows and ancestors. A resize hands off
// the row tables and a rebuild hands off all storage until the upload succeeds.
class RayAcceleration::Transaction {
public:
    explicit Transaction(std::shared_ptr<RayAcceleration> target) : target_(std::move(target)) {}
    Transaction(Transaction const&) = delete;
    Transaction& operator=(Transaction const&) = delete;
    ~Transaction();
    void commit() { target_.reset(); }
    [[nodiscard]] bool owns(RayAcceleration const* target) const { return target_.get() == target; }

private:
    friend class RayAcceleration;
    struct Row {
        std::size_t      index;
        RayInstanceInput source;
        RayGpuInstance   record;
    };
    struct Node {
        std::uint32_t index;
        RayBvhNode    node;
        double        cost;
    };
    std::shared_ptr<RayAcceleration>                   target_;
    std::optional<RayAcceleration>                     replaced_;
    std::shared_ptr<PackedRayGeometry const>           geometry_, poses_;
    std::vector<Row>                                   rows_;
    std::vector<Node>                                  nodes_;
    std::vector<std::pair<std::size_t, std::uint32_t>> roots_;
    bool                                               started_ = false;
    bool                                               rows_only_ = false;
};
} // namespace tajs::renderer
