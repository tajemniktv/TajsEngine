#include "engine/renderer/transport/ray_build_queue.h"

#include <gtest/gtest.h>

#include <array>
#include <cstring>

namespace tajs::renderer {
namespace {
auto indexed_strip(float offset) {
    auto source = std::make_shared<assets::MeshAsset>();
    for (unsigned column = 0; column != 9U; ++column) {
        float const x = offset + float(column);
        for (unsigned row = 0; row != 2U; ++row) {
            source->vertices.push_back({.position = {x, float(row), 0.F},
                                        .normal = {0.F, 0.F, 1.F},
                                        .uv = {float(column), float(row)},
                                        .tangent = {1.F, 0.F, 0.F, row == 0 ? 1.F : -1.F},
                                        .uv1 = {float(row), -float(column)},
                                        .color = {float(row), 0.25F, 0.75F, 1.F}});
        }
    }
    // Alternate distant sections in the authored order so the ray build
    // must map its leaves back to the shared index stream.
    for (auto column : {0U, 7U, 1U, 6U, 2U, 5U, 3U, 4U}) {
        unsigned const base = column * 2U;
        source->indices.insert(source->indices.end(), {base, base + 2U, base + 1U, base + 1U, base + 2U, base + 3U});
    }
    return source;
}

TEST(RendererSharedGeometry, PackedRayAtlasReferencesIndexedSources) {
    auto       first = indexed_strip(0.F);
    auto       second = indexed_strip(20.F);
    auto const first_blas = build_ray_blas(first, scene::RayBuildMethod::BinnedSah);
    auto const second_blas = build_ray_blas(second, scene::RayBuildMethod::BinnedSah);
    EXPECT_EQ(&first_blas->source(), first.get());
    EXPECT_EQ(first_blas->triangle_order_bytes(), first->indices.size() / 3U * sizeof(std::uint32_t));

    RayAtlasInput input;
    input.include(first_blas);
    input.include(second_blas);
    input.include(first_blas);
    auto const packed = input.pack();
    ASSERT_EQ(packed.atlas->meshes().size(), 2U);
    EXPECT_EQ(packed.atlas->triangle_directory_bytes(), 2U * sizeof(std::uint32_t));
    ASSERT_EQ(packed.triangle_bytes().size(), (first->indices.size() + second->indices.size()) / 3U * sizeof(RayGeometryTriangle));

    bool reordered = false;
    for (unsigned slot = 0; slot < 2; ++slot) {
        auto const&       source = slot == 0 ? *first : *second;
        auto const        first_triangle = packed.atlas->first_triangle(slot);
        auto const        mesh_count = source.indices.size() / 3U;
        std::vector<bool> seen(mesh_count);
        for (std::size_t local = 0; local < mesh_count; ++local) {
            RayGeometryTriangle triangle;
            std::memcpy(&triangle, packed.triangle_bytes().data() + (first_triangle + local) * sizeof(triangle), sizeof(triangle));
            ASSERT_LT(triangle.source_triangle, mesh_count);
            ASSERT_FALSE(seen[triangle.source_triangle]);
            seen[triangle.source_triangle] = true;
            reordered |= triangle.source_triangle != local;
            auto const& a = source.vertices[source.indices[triangle.source_triangle * 3U]];
            auto const& b = source.vertices[source.indices[triangle.source_triangle * 3U + 1U]];
            auto const& c = source.vertices[source.indices[triangle.source_triangle * 3U + 2U]];
            EXPECT_EQ(std::memcmp(&triangle.a, &a.position, sizeof(triangle.a)), 0);
            EXPECT_EQ(std::memcmp(&triangle.b, &b.position, sizeof(triangle.b)), 0);
            EXPECT_EQ(std::memcmp(&triangle.c, &c.position, sizeof(triangle.c)), 0);
            EXPECT_EQ(std::memcmp(&triangle.uv0_b, &b.uv, sizeof(triangle.uv0_b)), 0);
            EXPECT_EQ(std::memcmp(&triangle.uv1_c, &c.uv1, sizeof(triangle.uv1_c)), 0);
            EXPECT_EQ(std::memcmp(&triangle.color_a, &a.color, sizeof(triangle.color_a)), 0);
            EXPECT_EQ(std::memcmp(&triangle.previous_a, &a.position, sizeof(triangle.previous_a)), 0);
        }
    }
    EXPECT_TRUE(reordered);

    DirectX::XMFLOAT4X4 identity;
    DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
    RayAcceleration cpu;
    cpu.set_instances(std::array{RayInstanceInput{first_blas, identity}, RayInstanceInput{second_blas, identity}}, packed.atlas);
    auto const hit = cpu.trace_nearest({{20.25F, 0.25F, -2.F}, {0.F, 0.F, 1.F}});
    ASSERT_TRUE(hit);
    EXPECT_EQ(hit->instance, 1U);
    EXPECT_GE(hit->triangle, packed.atlas->first_triangle(1U));
    EXPECT_EQ(cpu.triangle(*hit).source_triangle, 0U);
    EXPECT_FLOAT_EQ(hit->distance, 2.F);
}
} // namespace
} // namespace tajs::renderer
