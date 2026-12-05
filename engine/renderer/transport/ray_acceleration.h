#pragma once

#include "engine/assets/mesh_asset.h"

#include <array>
#include <cstddef>
#include <span>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>

namespace tajs::renderer
    {
    inline constexpr std::uint32_t ray_bvh_leaf_flag = 0x8000'0000;

    struct RayBvhNode
        {
        DirectX::XMFLOAT3 minimum;
        std::uint32_t     left_or_first;
        DirectX::XMFLOAT3 maximum;
        std::uint32_t     right_or_count;
        };

    static_assert(sizeof(RayBvhNode) == 32);

    // Keep in sync with the structured-buffer layouts used by Slang.
    struct RayGeometryTriangle
        {
        DirectX::XMFLOAT3 a;
        std::uint32_t     source_triangle;
        DirectX::XMFLOAT3 b;
        std::uint32_t     normal_a;
        DirectX::XMFLOAT3 c;
        std::uint32_t     normal_b;
        DirectX::XMFLOAT2 uv0_a, uv0_b, uv0_c;
        DirectX::XMFLOAT2 uv1_a, uv1_b, uv1_c;
        std::uint32_t     normal_c;
        };

    struct RayGpuInstance
        {
        DirectX::XMFLOAT4X4 world_to_local;
        std::uint32_t       blas_root;
        std::int32_t        orientation_sign;
        std::uint32_t       casts_shadows = 1;
        std::uint32_t       padding       = 0;
        };

    static_assert(sizeof(RayGeometryTriangle) == 100);
    static_assert(offsetof(RayGeometryTriangle, uv0_a) == 48);
    static_assert(offsetof(RayGeometryTriangle, uv1_a) == 72);
    static_assert(offsetof(RayGeometryTriangle, normal_c) == 96);
    static_assert(sizeof(RayGpuInstance) == 80);
    static_assert(offsetof(RayGpuInstance, blas_root) == 64);
    static_assert(offsetof(RayGpuInstance, casts_shadows) == 72);

    class RayBlas
        {
        public:
            std::span <const RayBvhNode>          nodes() const { return nodes_; }
            std::span <const RayGeometryTriangle> triangles() const { return triangles_; }

        private:
            friend std::shared_ptr <const RayBlas> build_ray_blas(
                    std::span <const assets::MeshVertex>,
                    std::span <const std::uint32_t>
                    );
            std::vector <RayBvhNode>          nodes_;
            std::vector <RayGeometryTriangle> triangles_;
        };

    std::shared_ptr <const RayBlas> build_ray_blas(
            std::span <const assets::MeshVertex> vertices,
            std::span <const std::uint32_t>      indices
            );

    struct RayInstanceInput
        {
        std::shared_ptr <const RayBlas> blas;
        DirectX::XMFLOAT4X4             local_to_world;
        std::uint64_t                   key           = 0; // Optional stable entity identity for detecting order changes.
        bool                            casts_shadows = true;
        };

    struct RayAccelerationUpdate
        {
        bool blas_changed      = false;
        bool tlas_rebuilt      = false;
        bool tlas_refitted     = false;
        bool instances_changed = false;
        };

    struct RayQuery
        {
        DirectX::XMFLOAT3 origin;
        DirectX::XMFLOAT3 direction;
        float             minimum = 0;
        float             maximum = std::numeric_limits <float>::max();
        };

    struct RayHit
        {
        std::uint32_t     instance;
        std::uint32_t     triangle;
        float             distance;
        DirectX::XMFLOAT2 barycentrics;
        };

    class RayAcceleration
        {
        public:
            RayAccelerationUpdate set_instances(std::span <const RayInstanceInput> inputs);

            std::span <const RayBvhNode>          blas_nodes() const { return blas_nodes_; }
            std::span <const RayBvhNode>          tlas_nodes() const { return tlas_nodes_; }
            std::span <const RayGeometryTriangle> triangles() const { return triangles_; }
            std::span <const RayGpuInstance>      instances() const { return instances_; }

            // Geometry-only queries. Surface evaluation, sidedness and cutout are supplied by the consumer.
            std::optional <RayHit> trace_nearest(const RayQuery & ray) const;
            bool                   trace_any(const RayQuery & ray) const;

        private:
            std::optional <RayHit> trace(const RayQuery & ray, bool first_hit) const;

            std::vector <RayInstanceInput>                      sources_;
            std::unordered_map <const RayBlas *, std::uint32_t> roots_;
            std::vector <RayBvhNode>                            blas_nodes_, tlas_nodes_;
            std::vector <RayGeometryTriangle>                   triangles_;
            std::vector <RayGpuInstance>                        instances_;
            std::vector <std::uint32_t>                         tlas_parents_, tlas_leaves_;
        };
    } // namespace tajs::renderer
