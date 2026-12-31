#include "tests/native/renderer/compressed_order.h"
#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/render_fixture.h"

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/transport/ray_scene.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/transport/gpu_bvh.h"
#include "engine/renderer/transport/ray_build_queue.h"
#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <iostream>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using Microsoft::WRL::ComPtr;

auto make_mesh(unsigned count, bool collapsed = false) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    for (unsigned i = 0U; i < count; ++i) {
        float const x = static_cast<float>(i * 3U);
        float const z = static_cast<float>(i % 5U);
        mesh->vertices.push_back({.position = {x, 0, z}});
        mesh->vertices.push_back({.position = {x + 2, 0, z}});
        mesh->vertices.push_back({.position = {x, 2, z}});
        mesh->indices.insert(mesh->indices.end(), {3U * i, 3U * i + 1U, 3U * i + 2U});
    }
    if (collapsed) {
        for (auto& vertex : mesh->vertices) {
            vertex.position = {};
        }
    }
    return mesh;
}

auto build_mesh(assets::MeshAsset const& mesh) { return build_ray_blas(mesh.vertices, mesh.indices); }

GpuBvhResult build(graphics::Device& device, GpuBvhBuilder const& builder, PackedRayGeometry const& atlas, bool split,
                   ID3D12Resource* previous = nullptr, RayPartitions const* partitions = nullptr) {
    std::vector<std::byte> positions;
    positions.reserve(atlas.triangle_count() * (split ? ray_vertex_stride : sizeof(RayGeometryTriangle)));
    for (auto const& triangle : atlas.triangles()) {
        auto const bytes = std::as_bytes(std::span(&triangle, 1U)).first(split ? ray_vertex_stride : sizeof(RayGeometryTriangle));
        positions.insert(positions.end(), bytes.begin(), bytes.end());
    }
    graphics::StaticBufferUpload const upload{.bytes = positions, .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
    auto const                         inputs = graphics::upload_static_buffers(device, std::span(&upload, 1U));
    return builder.build(atlas, *inputs.front().Get(), split, previous, partitions);
}

template <class T> std::vector<T> read_buffer(graphics::Device& device, ID3D12Resource& buffer, D3D12_RESOURCE_STATES state) {
    auto const bytes = buffer.GetDesc().Width;
    auto       readback = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto&      list = device.begin();
    graphics::Device::transition(list, buffer, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0U, &buffer, 0U, bytes);
    graphics::Device::transition(list, buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
    device.submit(true);
    std::vector<T> result(bytes / sizeof(T));
    void*          data = nullptr;
    graphics::check(readback->Map(0U, nullptr, &data), "Read back GPU BVH test");
    std::memcpy(result.data(), data, bytes);
    constexpr D3D12_RANGE no_write{};
    readback->Unmap(0U, &no_write);
    return result;
}

struct Query {
    DirectX::XMFLOAT3 origin;
    unsigned          root;
};
static_assert(sizeof(Query) == 16);
using Hit = std::array<unsigned, 4>;

auto trace(graphics::Device& device, PackedRayGeometry const& atlas, GpuBvhResult const& tree, std::span<Query const> queries) {
    std::array<D3D12_ROOT_PARAMETER, 4> parameters{};
    constexpr std::array                registers{3U, 117U, 4U};
    for (unsigned i = 0U; i < registers.size(); ++i) {
        parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[i].Descriptor.ShaderRegister = registers[i];
    }
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = static_cast<unsigned>(parameters.size());
    description.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized, errors;
    graphics::check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
                    "Serialize GPU BVH test root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create GPU BVH test root");
    auto const pipeline = test::compute_pipeline(device, *root.Get(), test::shader_assets() / "ValidateGpuBvh.dxil");
    auto const payload = atlas.triangles() | std::ranges::to<std::vector>();
    auto const triangles = device.upload(std::as_bytes(std::span(payload)));
    auto const input = device.upload(std::as_bytes(queries));
    auto const output =
        graphics::create_buffer(device.native(), queries.size() * sizeof(Hit), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                L"GPU BVH test hits", graphics::MemorySubsystem::RayTracing, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto& list = device.begin();
    graphics::Device::transition(list, *tree.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    graphics::Device::transition(list, *output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list.SetComputeRootSignature(root.Get());
    list.SetPipelineState(pipeline.Get());
    list.SetComputeRootShaderResourceView(0U, triangles->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(1U, tree.nodes->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(2U, input->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(3U, output->GetGPUVirtualAddress());
    list.Dispatch(static_cast<unsigned>(queries.size()), 1U, 1U);
    graphics::Device::transition(list, *tree.nodes.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    device.submit(true);
    return read_buffer<Hit>(device, *output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

void check_hits(graphics::Device& device, PackedRayGeometry const& atlas, GpuBvhResult const& tree) {
    std::vector<Query>  queries;
    std::vector<Hit>    expected;
    DirectX::XMFLOAT4X4 identity;
    DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
    for (auto const& mesh : atlas.meshes()) {
        auto const      root = tree.roots.at(atlas.root(*mesh));
        RayAcceleration cpu;
        cpu.set_instances(std::array{RayInstanceInput{mesh, identity}});
        for (auto const& triangle : mesh->triangles()) {
            // Powers of two make these distances and barycentrics exactly representable.
            DirectX::XMFLOAT3 const origin{triangle.a.x + (triangle.b.x - triangle.a.x) * .25F, .5F, -1.F};
            queries.push_back({origin, root});
            auto const hit = cpu.trace_nearest({origin, {0, 0, 1}, 0, 100});
            ASSERT_TRUE(hit);
            expected.push_back({cpu.triangle(*hit).source_triangle, std::bit_cast<unsigned>(hit->distance),
                                std::bit_cast<unsigned>(hit->barycentrics.x), std::bit_cast<unsigned>(hit->barycentrics.y)});
        }
        queries.push_back({{0, 3, -1}, root});
        expected.push_back({std::numeric_limits<unsigned>::max(), std::bit_cast<unsigned>(100.F), 0U, 0U});
    }
    EXPECT_EQ(trace(device, atlas, tree, queries), expected);
}

void check_partition_tree(graphics::Device& device, PackedRayGeometry const& atlas, GpuBvhResult const& tree) {
    auto const nodes = read_buffer<RayBvhNode>(device, *tree.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ASSERT_EQ(nodes.size(), atlas.nodes().size());
    std::vector<unsigned> visits(nodes.size());
    auto const            visit = [&](auto const& self, unsigned cpu_index, unsigned gpu_index) -> void {
        ASSERT_LT(gpu_index, nodes.size());
        ASSERT_EQ(visits[gpu_index]++, 0U);
        auto const& expected = atlas.nodes()[cpu_index];
        auto const& node = nodes[gpu_index];
        ASSERT_EQ(std::memcmp(&node.minimum, &expected.minimum, sizeof(node.minimum)), 0);
        ASSERT_EQ(std::memcmp(&node.maximum, &expected.maximum, sizeof(node.maximum)), 0);
        if ((expected.right_or_count & ray_bvh_leaf_flag) != 0U) {
            EXPECT_EQ(node.left_or_first, expected.left_or_first);
            EXPECT_EQ(node.right_or_count, expected.right_or_count);
            return;
        }
        ASSERT_NO_FATAL_FAILURE(self(self, expected.left_or_first, node.left_or_first));
        ASSERT_NO_FATAL_FAILURE(self(self, expected.right_or_count, node.right_or_count));
    };
    for (auto const& mesh : atlas.meshes()) {
        auto const root = atlas.root(*mesh);
        ASSERT_EQ(tree.roots.at(root), root);
        ASSERT_NO_FATAL_FAILURE(visit(visit, root, root));
    }
    ASSERT_EQ(std::ranges::count(visits, 1U), nodes.size());
    check_hits(device, atlas, tree);
}

TEST(RendererGpuBvhGpu, MedianAndSahPreserveEveryPartitionAcrossRefit) {
    graphics::Device    device(test::validation());
    GpuBvhBuilder const builder(device, test::shader_assets());
    auto const          single = build_mesh(*make_mesh(1));
    auto const          source = make_mesh(8193);
    for (auto const method : {scene::RayBuildMethod::Median, scene::RayBuildMethod::BinnedSah}) {
        auto const              mesh = build_ray_blas(source->vertices, source->indices, {}, method);
        PackedRayGeometry const atlas(std::array{single, mesh, build_mesh(*make_mesh(37))});
        auto const              partitions = ray_partitions(atlas);
        ASSERT_GT(partitions.levels.size(), 1U);
        auto const tree = build(device, builder, atlas, false, nullptr, &partitions);
        ASSERT_NO_FATAL_FAILURE(check_partition_tree(device, atlas, tree));
        auto moved = *source;
        moved.deformation_active = moved.previous_pose_valid = true;
        moved.previous_pose_source = source;
        for (auto& vertex : moved.vertices) {
            moved.previous_positions.push_back(vertex.position);
            vertex.position.z += 4.F;
        }
        auto const pose = mesh->try_refit(moved);
        ASSERT_TRUE(pose);
        PackedRayGeometry const updated(std::array{single, pose, atlas.meshes().back()});
        ASSERT_TRUE(gpu_bvh_can_refit(atlas, updated));
        auto const refit = build(device, builder, updated, true, tree.nodes.Get(), &partitions);
        ASSERT_NO_FATAL_FAILURE(check_partition_tree(device, updated, refit));
    }
}

TEST(RendererGpuBvhGpu, MixedAtlasRefitRetainsLeafOrderAndMatchesCpu) {
    graphics::Device        device(test::validation());
    GpuBvhBuilder const     builder(device, test::shader_assets());
    auto const              single = build_mesh(*make_mesh(1));
    auto const              source = make_mesh(33);
    auto const              original = build_mesh(*source);
    PackedRayGeometry const initial(std::array{single, original});
    auto const              tree = build(device, builder, initial, false);
    ASSERT_EQ(tree.node_count, 18U);
    ASSERT_EQ(tree.roots.at(initial.root(*original)), 1U);
    check_hits(device, initial, tree);

    auto pose = *source;
    pose.previous_pose_source = source;
    pose.deformation_active = pose.previous_pose_valid = true;
    for (auto& vertex : pose.vertices) {
        pose.previous_positions.push_back(vertex.position);
        vertex.position.x = -vertex.position.x;
        vertex.position.z += 8.F;
    }
    auto const moved = original->try_refit(pose);
    ASSERT_TRUE(moved);
    PackedRayGeometry const updated(std::array{single, moved});
    ASSERT_TRUE(gpu_bvh_can_refit(initial, updated));
    auto const refit = build(device, builder, updated, true, tree.nodes.Get());
    check_hits(device, updated, refit);
    check_hits(device, initial, tree);
    auto const before = read_buffer<RayBvhNode>(device, *tree.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto const after = read_buffer<RayBvhNode>(device, *refit.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ASSERT_EQ(before.size(), after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(before[i].left_or_first, after[i].left_or_first);
        EXPECT_EQ(before[i].right_or_count, after[i].right_or_count);
    }
    EXPECT_EQ(after[1].minimum.z, before[1].minimum.z + 8.F);
    // Mirroring reverses the order within a Morton cell on the other axes.
    // Rebuilding instead of consuming the previous leaf order must be detectable.
    auto const rebuilt = build(device, builder, updated, true);
    auto const reordered = read_buffer<RayBvhNode>(device, *rebuilt.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    EXPECT_FALSE(std::ranges::equal(after, reordered, {}, &RayBvhNode::left_or_first, &RayBvhNode::left_or_first));
    check_hits(device, updated, rebuilt);
    std::swap(pose.indices[0], pose.indices[1]);
    ASSERT_FALSE(original->try_refit(pose));
    EXPECT_FALSE(gpu_bvh_can_refit(initial, PackedRayGeometry(std::array{single, build_mesh(pose)})));
}

TEST(RendererGpuBvhGpu, EqualKeysAtGroupLimitUseStableTriangleOrder) {
    graphics::Device        device(test::validation());
    GpuBvhBuilder const     builder(device, test::shader_assets());
    auto const              mesh = build_mesh(*make_mesh(4096, true));
    PackedRayGeometry const atlas(std::array{mesh});
    ASSERT_TRUE(gpu_bvh_supported(atlas));
    auto const a = build(device, builder, atlas, false);
    auto const b = build(device, builder, atlas, true);
    auto const first = read_buffer<RayBvhNode>(device, *a.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto const second = read_buffer<RayBvhNode>(device, *b.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ASSERT_EQ(first.size(), 2047U);
    ASSERT_EQ(first.size(), second.size());
    EXPECT_EQ(std::memcmp(first.data(), second.data(), first.size() * sizeof(RayBvhNode)), 0);
    for (unsigned leaf = 0U; leaf < 1024U; ++leaf) {
        auto const& node = first[1023U + leaf];
        EXPECT_EQ(node.left_or_first, 4U * leaf);
        EXPECT_EQ(node.right_or_count, ray_bvh_leaf_flag | 4U);
    }
}
TEST(RendererGpuBvhGpu, MultipleGroupsKeepDistinctMeshRootsAcrossRefit) {
    graphics::Device        device(test::validation());
    GpuBvhBuilder const     builder(device, test::shader_assets());
    auto const              source = make_mesh(8193);
    auto const              large = build_mesh(*source);
    auto const              single = build_mesh(*make_mesh(1));
    auto const              other = build_mesh(*make_mesh(4097));
    PackedRayGeometry const atlas(std::array{large, single, other});
    ASSERT_TRUE(gpu_bvh_supported(atlas));
    auto const tree = build(device, builder, atlas, true);
    ASSERT_EQ(tree.node_count, (2U * 2049U - 1U) + 1U + (2U * 1025U - 1U));
    ASSERT_EQ(tree.roots.size(), 3U);
    check_hits(device, atlas, tree);
    auto pose = *source;
    pose.previous_pose_source = source;
    pose.deformation_active = pose.previous_pose_valid = true;
    for (auto& vertex : pose.vertices) {
        pose.previous_positions.push_back(vertex.position);
        vertex.position.z += 8.F;
    }
    auto const moved = large->try_refit(pose);
    ASSERT_TRUE(moved);
    PackedRayGeometry const updated(std::array{moved, single, other});
    ASSERT_TRUE(gpu_bvh_can_refit(atlas, updated));
    auto const refit = build(device, builder, updated, false, tree.nodes.Get());
    check_hits(device, updated, refit);
    auto const before = read_buffer<RayBvhNode>(device, *tree.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto const after = read_buffer<RayBvhNode>(device, *refit.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto const root = tree.roots.at(atlas.root(*large));
    ASSERT_EQ(root, refit.roots.at(updated.root(*moved)));
    EXPECT_EQ(after.at(root).minimum.z, before.at(root).minimum.z + 8.F);
    EXPECT_EQ(after.at(root).maximum.z, before.at(root).maximum.z + 8.F);
    ASSERT_EQ(before.size(), after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        ASSERT_EQ(before[i].left_or_first, after[i].left_or_first);
        ASSERT_EQ(before[i].right_or_count, after[i].right_or_count);
    }
}

// Decode the traversal ABI independently. Derive children from the original
// binary tree, without consulting the CPU dispatch plan or its child words.
void check_compressed_tree(graphics::Device& device, PackedRayGeometry const& atlas, GpuBvhResult const& tree) {
    auto const nodes = read_buffer<RayBvhNode>(device, *tree.nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ASSERT_EQ(nodes.size(), tree.node_count);
    ASSERT_EQ(tree.roots.size(), atlas.meshes().size());
    auto const            binary = atlas.nodes();
    std::vector<unsigned> visits(nodes.size());
    using Coordinates = std::array<float, 3>;
    auto const visit = [&](auto const& self, unsigned source, unsigned output) -> void {
        ASSERT_LE(output, nodes.size());
        ASSERT_GE(nodes.size() - output, 3U);
        for (unsigned slot = output; slot < output + 3U; ++slot)
            ASSERT_EQ(visits[slot]++, 0U);
        auto const words = std::bit_cast<std::array<unsigned, 24>>(std::array{nodes[output], nodes[output + 1U], nodes[output + 2U]});
        auto const count = words[3] >> 24U;
        std::vector<unsigned> children;
        auto const            descend = [&](auto const& recurse, unsigned index, unsigned depth) -> void {
            auto const& node = binary[index];
            if (depth == 3U || (node.right_or_count & ray_bvh_leaf_flag)) {
                children.push_back(index);
                return;
            }
            recurse(recurse, node.left_or_first, depth + 1U);
            recurse(recurse, node.right_or_count, depth + 1U);
        };
        descend(descend, source, 0U);
        ASSERT_EQ(count, children.size());
        ASSERT_GE(count, 2U);
        ASSERT_LE(count, 8U);
        auto const order = test::compressed_source_order(nodes, output);
        for (unsigned index = 0; index < count; ++index) {
            auto const  slot = order[index];
            auto const& child = binary[children[index]];
            auto const  low = std::bit_cast<Coordinates>(child.minimum);
            auto const  high = std::bit_cast<Coordinates>(child.maximum);
            for (unsigned axis = 0; axis < 3; ++axis) {
                auto const origin = std::bit_cast<float>(words[axis]);
                auto const scale = std::bit_cast<float>(((words[3] >> (8 * axis)) & 255U) << 23U);
                ASSERT_TRUE(std::isnormal(scale) && scale > 0.F);
                EXPECT_EQ(origin, std::bit_cast<Coordinates>(binary[source].minimum)[axis]);
                auto decode = [&](unsigned plane) {
                    auto const word = words[4U + axis * 4U + plane + slot / 4U];
                    return origin + scale * static_cast<float>((word >> ((slot % 4U) * 8U)) & 255U);
                };
                auto const lo = decode(0), hi = decode(2);
                ASSERT_TRUE(std::isfinite(lo) && std::isfinite(hi));
                EXPECT_LE(lo, low[axis]);
                EXPECT_GE(hi, high[axis]);
                // Reject an encoder that merely assigns the full grid to every child.
                EXPECT_LE(low[axis] - lo, 2.F * scale);
                EXPECT_LE(hi - high[axis], 2.F * scale);
            }
            auto const reference = words[16U + slot];
            if (child.right_or_count & ray_bvh_leaf_flag) {
                ASSERT_NE(reference & ray_bvh_leaf_flag, 0U);
                EXPECT_EQ(reference & 0x1fff'ffffU, child.left_or_first);
                EXPECT_EQ(((reference >> 29U) & 3U) + 1U, child.right_or_count & ~ray_bvh_leaf_flag);
            } else {
                ASSERT_GT(reference, output);
                ASSERT_NO_FATAL_FAILURE(self(self, children[index], reference));
            }
        }
    };
    for (auto const& mesh : atlas.meshes()) {
        auto const source = atlas.root(*mesh);
        auto const root = tree.roots.at(source);
        ASSERT_LT(root, nodes.size());
        auto const& node = nodes[root];
        if (gpu_ray_traversal(node) == scene::RayTraversalMethod::Compressed8) {
            ASSERT_EQ(visits[root]++, 0U);
            EXPECT_EQ(std::bit_cast<Coordinates>(node.minimum), std::bit_cast<Coordinates>(binary[source].minimum));
            EXPECT_EQ(std::bit_cast<Coordinates>(node.maximum), std::bit_cast<Coordinates>(binary[source].maximum));
            ASSERT_NO_FATAL_FAILURE(visit(visit, source, node.left_or_first & ~ray_bvh_leaf_flag));
        } else {
            ASSERT_EQ(gpu_ray_traversal(node), scene::RayTraversalMethod::Binary);
            for (unsigned i = 0; i < mesh->nodes().size(); ++i) {
                ASSERT_LT(root + i, nodes.size());
                ASSERT_EQ(visits[root + i]++, 0U);
                auto expected = binary[source + i];
                if (!(expected.right_or_count & ray_bvh_leaf_flag)) {
                    expected.left_or_first = root + mesh->nodes()[i].left_or_first;
                    expected.right_or_count = root + mesh->nodes()[i].right_or_count;
                }
                EXPECT_EQ(std::memcmp(&nodes[root + i], &expected, sizeof(expected)), 0);
            }
        }
    }
    EXPECT_EQ(std::ranges::count(visits, 1U), nodes.size());
}

TEST(RendererGpuBvhGpu, CompressedGroupsEncloseEveryChildAndIsolateFallbacks) {
    graphics::Device    device(test::validation());
    GpuBvhBuilder const builder(device, test::shader_assets());
    auto                source = make_mesh(1031);
    for (auto& vertex : source->vertices) {
        // Off-grid, mixed-sign X, and Y steps small relative to their origin.
        vertex.position.x = vertex.position.x * .113F - 73.123F;
        vertex.position.y += 1'000'000.F;
        vertex.position.z *= .007F;
    }
    auto extreme = make_mesh(17);
    for (auto& vertex : extreme->vertices)
        vertex.position.y += 0x1p84F;
    auto const single = build_mesh(*make_mesh(1));
    auto const small_mesh = build_mesh(*make_mesh(8));
    auto const flat = build_mesh(*make_mesh(37, true));
    auto const fallback = build_mesh(*extreme);
    using Mode = CompressedPartitions::Mode;
    for (auto method : {scene::RayBuildMethod::Median, scene::RayBuildMethod::BinnedSah, scene::RayBuildMethod::Morton}) {
        auto          mesh = build_ray_blas(source->vertices, source->indices, {}, method);
        RayAtlasInput input{
            .traversal = scene::RayTraversalMethod::Compressed8, .separate = method != scene::RayBuildMethod::Median, .partitioned = true};
        for (auto const& part : {mesh, single, small_mesh, flat, fallback})
            input.include(part);
        auto const packed = input.pack();
        ASSERT_TRUE(packed.alternate.nodes.empty());
        auto const& plan = packed.compressed;
        ASSERT_TRUE(plan);
        ASSERT_GT(plan->levels.size(), 1U);
        ASSERT_EQ(plan->meshes.size(), 5U);
        EXPECT_EQ(plan->meshes[0].mode, Mode::Group);
        EXPECT_EQ(plan->meshes[1].mode, Mode::SingleLeaf);
        EXPECT_EQ(plan->meshes[2].mode, Mode::BinarySize);
        EXPECT_EQ(plan->meshes[3].mode, Mode::Group);
        EXPECT_EQ(plan->meshes[4].mode, Mode::BinaryRange);
        graphics::StaticBufferUpload const upload{.bytes = packed.triangle_bytes(),
                                                  .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        auto const                         inputs = graphics::upload_static_buffers(device, std::span(&upload, 1U));
        auto const tree = builder.build_compressed(*packed.atlas, *inputs.front().Get(), input.separate, plan, {}, true);
        EXPECT_EQ(tree.work.node_upload_bytes, small_mesh->nodes().size_bytes() + fallback->nodes().size_bytes());
        EXPECT_EQ(tree.work.topology_bytes, std::span(plan->jobs).size_bytes() + std::span(plan->children).size_bytes());
        EXPECT_EQ(tree.work.scratch_bytes, plan->jobs.size() * sizeof(DirectX::XMFLOAT3));
        EXPECT_EQ(tree.work.dispatches, plan->levels.size());
        ASSERT_NO_FATAL_FAILURE(check_compressed_tree(device, *packed.atlas, tree));
        std::cout << "Compressed8 " << scene::ray_build_names[static_cast<unsigned>(method)] << " nodes=" << tree.node_count
                  << " fallback_B=" << tree.work.node_upload_bytes << " topology_B=" << tree.work.topology_bytes
                  << " scratch_B=" << tree.work.scratch_bytes << " dispatches=" << tree.work.dispatches;
        std::array<double, 2> times{};
        std::array<bool, 2>   available{};
        if (tree.timings)
            tree.timings->read(times, available);
        if (available[0] && available[1])
            std::cout << " topology_and_fallback_copy_gpu_ms=" << times[0] << " build_gpu_ms=" << times[1];
        else
            std::cout << " GPU timing unavailable";
        std::cout << '\n';
    }
}

TEST(RendererGpuBvhGpu, CompressedRefitSharesTopologyAndRejectsLateReplacement) {
    using namespace std::chrono_literals;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    auto const       shaders = test::shader_assets();
    auto const       source = make_mesh(1031);
    auto const       original = build_mesh(*source);
    auto const       rigid = build_mesh(*make_mesh(19));
    auto const       single = build_mesh(*make_mesh(1));
    std::array       placements{RayInstanceInput{.blas = original}, RayInstanceInput{.blas = single}, RayInstanceInput{.blas = rigid}};
    std::shared_ptr<RayBuildQueue::AtlasTicket> ticket;
    RayAtlasRequest request{.kind = RayAtlasKind::Unified,
                            .settings = {.traversal = scene::RayTraversalMethod::Compressed8, .gpu_binary = true},
                            .shaders = shaders};
    auto const      check = [&](RenderRayGeometry const& bound) {
        GpuBvhResult tree{.nodes = bound.nodes, .node_count = bound.node_count, .roots = bound.gpu_roots};
        ASSERT_NO_FATAL_FAILURE(check_compressed_tree(device, *bound.atlas, tree));
        ASSERT_NO_FATAL_FAILURE(check_hits(device, *bound.atlas, tree));

        auto                               packed = gpu_ray_nodes(*bound.atlas, scene::RayTraversalMethod::Compressed8);
        graphics::StaticBufferUpload const upload{.bytes = std::as_bytes(std::span(packed.nodes)),
                                                  .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        auto                               uploaded = graphics::upload_static_buffers(device, std::span(&upload, 1U));
        tree.nodes = uploaded.front();
        tree.roots = std::move(packed.roots);
        ASSERT_NO_FATAL_FAILURE(check_hits(device, *bound.atlas, tree));
    };
    auto const first = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(first.uploaded && first.buffers->compressed);
    ASSERT_NO_FATAL_FAILURE(check(*first.buffers));
    auto pose = *source;
    pose.previous_pose_source = source;
    pose.deformation_active = pose.previous_pose_valid = true;
    for (auto& vertex : pose.vertices) {
        pose.previous_positions.push_back(vertex.position);
        vertex.position.x = 2.F * vertex.position.x - 1024.F;
        vertex.position.z += 8.F;
    }
    placements[0].blas = original->try_refit(pose);
    ASSERT_TRUE(placements[0].blas);
    request.previous = first.buffers.get();
    auto const second = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(second.uploaded && second.buffers->gpu_refitted);
    ASSERT_EQ(second.buffers->compressed, first.buffers->compressed);
    EXPECT_EQ(second.buffers->work.topology_bytes, 0U);
    EXPECT_EQ(second.buffers->work.node_upload_bytes, 0U);
    EXPECT_NE(second.buffers->nodes.Get(), first.buffers->nodes.Get());
    ASSERT_NO_FATAL_FAILURE(check(*second.buffers));
    ASSERT_NO_FATAL_FAILURE(check(*first.buffers));

    // Hold a stale result alive across replacement, regardless of worker timing.
    // The superseding request must select a different ticket and only its roots.
    std::swap(pose.indices[0], pose.indices[1]);
    ASSERT_FALSE(original->try_refit(pose));
    placements[0].blas = build_mesh(pose);
    request.previous = second.buffers.get();
    request.defer = true;
    auto stale_mesh = placements[0].blas;
    ASSERT_TRUE(resources.ray_geometry(placements, ticket, request).pending);
    auto stale = ticket;
    ASSERT_TRUE(stale);
    placements[0].blas = build_mesh(*make_mesh(63));
    ASSERT_TRUE(resources.ray_geometry(placements, ticket, request).pending);
    ASSERT_TRUE(ticket && ticket != stale);
    ASSERT_EQ(stale->result.wait_for(5s), std::future_status::ready);
    ASSERT_NO_FATAL_FAILURE(check(*second.buffers));
    request.defer = false;
    auto const replaced = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(replaced.uploaded && replaced.background);
    EXPECT_TRUE(replaced.buffers->atlas->contains(*placements[0].blas));
    EXPECT_FALSE(replaced.buffers->atlas->contains(*stale_mesh));
    EXPECT_FALSE(replaced.buffers->gpu_refitted);
    EXPECT_NE(second.buffers->compressed, replaced.buffers->compressed);
    EXPECT_GT(replaced.buffers->work.topology_bytes, 0U);
    ASSERT_NO_FATAL_FAILURE(check(*replaced.buffers));
}

TEST(RendererGpuBvhGpu, CompressedLayoutReportsEachBoundMesh) {
    graphics::Device              device(test::validation());
    scene::RayBuildSettings const settings{.traversal = scene::RayTraversalMethod::Compressed8, .gpu_binary = true};
    Renderer view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, scene::RayGeometryMode::Rebuild, settings);
    view.resize(64U, 48U);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto place = [&](unsigned id, unsigned count) {
        auto section = test::section(id);
        auto mesh = make_mesh(count);
        mesh->min = {0, 0, 0};
        mesh->max = {3.F * static_cast<float>(count), 2, 4};
        section.mesh = mesh;
        world.sections.push_back(section);
    };
    place(1, 8);
    // Two binary leaves need three slots, fewer than the header plus group.
    auto const fallback = test::publish(view, world, true);
    EXPECT_EQ(fallback.ray_gpu_meshes, 0U);
    EXPECT_EQ(fallback.ray_gpu_fallback_meshes, 1U);
    EXPECT_EQ(fallback.ray_node_upload_bytes, 3U * sizeof(RayBvhNode));
    EXPECT_EQ(fallback.ray_gpu_dispatches, 0U);

    place(2, 1);
    place(3, 37);
    auto duplicate = world.sections.back();
    duplicate.id = 4;
    world.sections.push_back(duplicate);
    auto const mixed = test::publish(view, world, true);
    EXPECT_EQ(mixed.ray_gpu_meshes, 2U);
    EXPECT_EQ(mixed.ray_gpu_fallback_meshes, 1U);
    EXPECT_EQ(mixed.ray_node_upload_bytes, 3U * sizeof(RayBvhNode));
    auto const rows = view.ray_mesh_layouts();
    ASSERT_EQ(rows.size(), 3U);
    for (auto const& row : rows) {
        EXPECT_EQ(row.gpu_refitted, false);
        EXPECT_FALSE(row.pose_atlas);
        EXPECT_EQ(row.gpu_built, row.entity != 1U);
        EXPECT_EQ(row.placements, row.entity >= 3U ? 2U : 1U);
        EXPECT_EQ(row.traversal, row.entity >= 3U ? scene::RayTraversalMethod::Compressed8 : scene::RayTraversalMethod::Binary);
        EXPECT_EQ(row.fallback, row.entity == 1U   ? RayMeshFallback::CompressionSize
                                : row.entity == 2U ? RayMeshFallback::SingleLeaf
                                                   : RayMeshFallback::None);
    }
}

// Compare staged bytes with the immutable CPU oracle even when attributes
// live in a second buffer and the changed mesh is between two retained spans.
void check_atlas_payload(graphics::Device& device, RenderRayGeometry const& bound) {
    constexpr auto state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    auto const     positions = read_buffer<std::byte>(device, *bound.triangles.Get(), state);
    auto const     payload = bound.atlas->triangles() | std::ranges::to<std::vector>();
    auto const     triangles = std::span(payload);
    if (bound.attributes) {
        auto const attributes = read_buffer<std::byte>(device, *bound.attributes.Get(), state);
        ASSERT_EQ(positions.size(), triangles.size() * ray_vertex_stride);
        ASSERT_EQ(attributes.size(), triangles.size() * ray_attribute_stride);
        for (std::size_t index = 0; index < triangles.size(); ++index) {
            auto const record = std::as_bytes(triangles.subspan(index, 1));
            ASSERT_TRUE(std::ranges::equal(record.first(ray_vertex_stride),
                                           std::span(positions).subspan(index * ray_vertex_stride, ray_vertex_stride)));
            ASSERT_TRUE(std::ranges::equal(record.subspan(ray_vertex_stride),
                                           std::span(attributes).subspan(index * ray_attribute_stride, ray_attribute_stride)));
        }
    } else {
        ASSERT_TRUE(std::ranges::equal(positions, std::as_bytes(triangles)));
    }
    GpuBvhResult tree{.nodes = bound.nodes, .node_count = bound.node_count, .roots = bound.gpu_roots};
    if (bound.compressed) {
        ASSERT_NO_FATAL_FAILURE(check_compressed_tree(device, *bound.atlas, tree));
        ASSERT_NO_FATAL_FAILURE(check_hits(device, *bound.atlas, tree));
    } else {
        ASSERT_NO_FATAL_FAILURE(check_partition_tree(device, *bound.atlas, tree));
    }
}

TEST(RendererGpuBvhGpu, RigidDetailRevisitsReuseAtlas) {
    auto const       shaders = test::shader_assets();
    graphics::Device device(test::validation());
    auto const       budget = device.video_memory_budget();
    if (!budget || budget->budget_bytes <= budget->usage_bytes + (8U << 20))
        GTEST_SKIP() << "Insufficient measured memory for optional detail retention";
    RenderResources resources(device);
    RayAtlasRequest request{.kind = RayAtlasKind::Unified,
                            .settings = {.traversal = scene::RayTraversalMethod::Compressed8, .split_triangles = true, .gpu_binary = true},
                            .shaders = shaders};
    std::shared_ptr<RayBuildQueue::AtlasTicket> ticket;
    auto                                        first = make_mesh(113);
    auto                                        second = make_mesh(211);
    auto const                                  shared = build_mesh(*make_mesh(1031));
    std::vector<RayInstanceInput>               placements{{.blas = shared}, {.blas = build_mesh(*first)}, {.blas = build_mesh(*second)}};
    resources.remember_rigid_blas(first, placements[1].blas, true);
    resources.remember_rigid_blas(second, placements[2].blas, true);
    EXPECT_FALSE(resources.find_rigid_blas(*first, scene::RayBuildMethod::Median));
    auto initial = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(initial.buffers);
    request.previous = initial.buffers.get();
    placements[1].blas = build_mesh(*make_mesh(59));
    placements[2].blas = build_mesh(*make_mesh(107));
    auto next = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(next.buffers);
    ASSERT_EQ(next.update.retained_bytes, (113U + 211U) * sizeof(RayGeometryTriangle));
    request.previous = next.buffers.get();
    initial.buffers.reset();
    resources.prune();
    placements[1].blas = resources.find_rigid_blas(*first, request.settings.build);
    placements[2].blas = resources.find_rigid_blas(*second, request.settings.build);
    ASSERT_TRUE(placements[1].blas && placements[2].blas);
    auto back = resources.ray_geometry(placements, ticket, request);
    ASSERT_EQ(back.buffers, next.buffers);
    EXPECT_EQ(back.update.action, RayAtlasAction::Reuse);
    EXPECT_EQ(back.update.upload_bytes + back.update.gpu_copy_bytes, 0U);
    ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *back.buffers));
    // Admit the first retired LOD with node and build headroom, but
    // never both. The active cut must remain fully represented.
    device.set_optional_growth_limit(3U * 113U * sizeof(RayGeometryTriangle));
    placements[1].blas = build_mesh(*make_mesh(71));
    placements[2].blas = build_mesh(*make_mesh(139));
    auto limited = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(limited.buffers);
    EXPECT_EQ(limited.update.retained_bytes, 113U * sizeof(RayGeometryTriangle));
    ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *limited.buffers));
    device.set_optional_growth_limit(0);
    placements[1].blas = build_mesh(*make_mesh(73));
    placements[2].blas = build_mesh(*make_mesh(137));
    auto constrained = resources.ray_geometry(placements, ticket, request);
    EXPECT_EQ(constrained.update.retained_bytes, 0U);
}

TEST(RendererGpuBvhCpu, CameraPageSlotsPreserveRayLeaves) {
    std::array meshes{build_mesh(*make_mesh(1)), build_mesh(*make_mesh(1))};
    auto const atlas = std::make_shared<PackedRayGeometry const>(meshes);
    auto const placement = [&](unsigned mesh, float x) {
        RayInstanceInput row{.blas = meshes[mesh], .key = mesh + 1U};
        DirectX::XMStoreFloat4x4(&row.local_to_world, DirectX::XMMatrixTranslation(x, 0.F, 0.F));
        return row;
    };
    auto const  acceleration = std::make_shared<RayAcceleration>();
    std::vector placements{placement(0U, 0.F), RayInstanceInput{}, placement(1U, 4.F)};
    ASSERT_TRUE(acceleration->set_instances(placements, atlas).tlas_rebuilt);
    auto const* nodes = acceleration->tlas_nodes().data();
    auto const  ray = [](float x) { return RayQuery{{x + .25F, .25F, -1.F}, {0.F, 0.F, 1.F}, 0.F, 3.F}; };
    auto const  check_hit = [&](float x, unsigned row, unsigned triangle) {
        auto const hit = acceleration->trace_nearest(ray(x));
        ASSERT_TRUE(hit);
        EXPECT_EQ(hit->instance, row);
        EXPECT_EQ(hit->triangle, triangle);
    };
    auto const stage = [&](RayAcceleration::Transaction& transaction, auto const& packed) {
        return acceleration->set_instances(placements, packed, {}, scene::RayBuildSettings{}.instance_build, 0.F, &transaction);
    };
    for (auto count : {5U, 3U}) {
        SCOPED_TRACE(count);
        auto const before = acceleration->instances();
        placements.resize(count);
        for (bool commit : {false, true}) {
            // The first publication is abandoned. Retry from the exact previous table.
            ASSERT_EQ(acceleration->instances().data(), before.data());
            ASSERT_EQ(acceleration->instances().size(), before.size());
            RayAcceleration::Transaction transaction(acceleration);
            auto const                   update = stage(transaction, atlas);
            EXPECT_TRUE(update.instances_changed);
            EXPECT_FALSE(update.blas_changed || update.tlas_rebuilt || update.tlas_refitted);
            ASSERT_EQ(acceleration->instances().size(), count);
            EXPECT_EQ(acceleration->tlas_nodes().data(), nodes);
            EXPECT_FALSE(acceleration->has_blas(1U));
            for (auto row = 3U; row < count; ++row) {
                EXPECT_FALSE(acceleration->has_blas(row));
            }
            check_hit(4.F, 2U, 1U);
            if (commit) {
                transaction.commit();
            }
        }
        EXPECT_EQ(acceleration->instances().size(), count);
    }

    // Both the BLAS offsets and the bounds can change while a camera suffix grows.
    auto const reversed = std::make_shared<PackedRayGeometry const>(std::array{meshes[1], meshes[0]});
    placements.resize(5);
    placements[2] = placement(1U, 8.F);
    placements[2].casts_shadows = false;
    auto const* original_rows = acceleration->instances().data();
    {
        RayAcceleration::Transaction rejected(acceleration);
        auto const                   update = stage(rejected, reversed);
        EXPECT_TRUE(update.blas_changed && update.tlas_refitted);
        EXPECT_FALSE(update.tlas_rebuilt);
        EXPECT_EQ(acceleration->instances()[0].blas_root, 1U);
        EXPECT_EQ(acceleration->instances()[2].casts_shadows, 0U);
        EXPECT_FALSE(acceleration->trace_any(ray(4.F)));
        check_hit(8.F, 2U, 0U);
    }
    EXPECT_EQ(acceleration->atlas(), atlas.get());
    EXPECT_EQ(acceleration->instances().data(), original_rows);
    ASSERT_EQ(acceleration->instances().size(), 3U);
    EXPECT_EQ(acceleration->instances()[0].blas_root, 0U);
    EXPECT_EQ(acceleration->instances()[2].casts_shadows, 1U);
    EXPECT_FALSE(acceleration->trace_any(ray(8.F)));
    check_hit(4.F, 2U, 1U);
    ASSERT_TRUE(acceleration->set_instances(placements, reversed).tlas_refitted);
    check_hit(8.F, 2U, 0U);

    // Removing an interior hole shifts a live ray slot even though the
    // discarded last slot is empty and the set of meshes is identical.
    placements.erase(placements.begin() + 1);
    ASSERT_TRUE(acceleration->set_instances(placements, reversed).tlas_rebuilt);
    check_hit(8.F, 1U, 0U);
}

TEST(RendererGpuBvhGpu, RejectedRayPublicationRestoresQueries) {
    graphics::Device         device(test::validation());
    RenderResources          resources(device);
    graphics::DescriptorHeap descriptors(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                         frame_layout::indexed_ray_geometry_srv + 1U);
    RayScene                 rays(resources, descriptors, test::shader_assets());
    auto const               mesh = build_mesh(*make_mesh(4U));
    auto const               placement = [&](std::uint64_t key, float x) {
        RayInstanceInput row{.blas = mesh, .key = key};
        DirectX::XMStoreFloat4x4(&row.local_to_world, DirectX::XMMatrixTranslation(x, 0.F, 0.F));
        return row;
    };
    std::vector                               placements{placement(1U, 0.F), placement(2U, 20.F)};
    std::vector<graphics::StaticBufferUpload> uploads;
    SceneUploadStats                          stats{};
    std::array<unsigned, 3>                   surface_rows{0, 1, 2};
    std::vector<unsigned>                     previous;
    auto const                                stage = [&] {
        uploads.clear();
        stats = {};
        return rays.prepare(placements, std::span(surface_rows).first(placements.size()), previous, uploads, stats, false, {}, false);
    };
    auto const publish = [&] {
        auto publication = stage();
        ASSERT_TRUE(publication);
        auto buffers = graphics::upload_static_buffers(device, uploads);
        rays.publish(std::move(*publication), buffers);
        previous.assign(surface_rows.begin(), surface_rows.begin() + placements.size());
    };
    publish();
    RayQuery const ray{{.25F, .25F, -1.F}, {0.F, 0.F, 1.F}, 0.F, 3.F};
    auto const*    old = rays.prepared_acceleration();
    ASSERT_NE(old, nullptr);
    auto const        nodes = old->tlas_nodes();
    auto const        rows = old->instances();
    std::vector const saved_nodes(nodes.begin(), nodes.end());
    std::vector const saved_rows(rows.begin(), rows.end());
    auto const        verify = [&] {
        ASSERT_EQ(rays.prepared_acceleration(), old);
        ASSERT_EQ(old->instances().data(), rows.data());
        ASSERT_EQ(old->tlas_nodes().data(), nodes.data());
        ASSERT_EQ(old->instances().size(), saved_rows.size());
        ASSERT_EQ(old->tlas_nodes().size(), saved_nodes.size());
        EXPECT_EQ(std::memcmp(saved_rows.data(), rows.data(), rows.size_bytes()), 0);
        EXPECT_EQ(std::memcmp(saved_nodes.data(), nodes.data(), nodes.size_bytes()), 0);
        EXPECT_TRUE(old->trace_any(ray));
    };
    verify();
    surface_rows = {1, 2, 3};
    {
        auto rejected = stage();
        ASSERT_TRUE(rejected);
        ASSERT_EQ(uploads.size(), 1U);
        EXPECT_EQ(stats.ray_surface_row_upload_bytes, 2U * sizeof(unsigned));
        EXPECT_THROW(rays.publish(std::move(*rejected), {}), std::invalid_argument);
    }
    verify();
    publish();
    EXPECT_EQ(stats.ray_surface_row_upload_bytes, 2U * sizeof(unsigned));
    verify();
    placements[0] = placement(1U, 1.F);
    placements[1].casts_shadows = false;
    // The refit stages a new GPU table while the old one is still live.
    // A range ceiling must reject even a placement in existing pool slack.
    device.wait_idle();
    {
        auto pending = stage();
        ASSERT_TRUE(pending);
        ASSERT_TRUE(stats.ray_tlas_refitted);
        ASSERT_FALSE(uploads.empty());
        constexpr auto group = graphics::MemorySubsystem::RayTracing;
        constexpr auto index = static_cast<std::size_t>(group);
        auto const     before = device.gpu_memory_snapshot();
        auto           policy = before.residency.policy;
        policy.budgets[index].hard_bytes = before.subsystem(group).allocated_bytes;
        device.set_residency_policy(policy);
        EXPECT_THROW(static_cast<void>(graphics::upload_static_buffers(device, uploads)), graphics::GpuResourceOutOfMemory);
        device.set_residency_policy(before.residency.policy);
        auto const after = device.gpu_memory_snapshot();
        EXPECT_EQ(after.residency.denied[index], before.residency.denied[index] + 1U);
        EXPECT_EQ(after.subsystem(group).allocated_bytes, before.subsystem(group).allocated_bytes);
    }
    verify();
    {
        auto rejected = stage();
        ASSERT_TRUE(rejected);
        EXPECT_TRUE(stats.ray_tlas_refitted);
        EXPECT_EQ(rays.prepared_acceleration(), nullptr);
        EXPECT_THROW(rays.publish(std::move(*rejected), {}), std::invalid_argument);
    }
    verify();
    placements.push_back(placement(3U, 40.F));
    {
        auto abandoned = stage();
        ASSERT_TRUE(abandoned);
        EXPECT_TRUE(stats.ray_tlas_rebuilt);
    }
    verify();
    placements.pop_back();
    placements[0].local_to_world = {};
    EXPECT_THROW(static_cast<void>(stage()), std::invalid_argument);
    verify();
    placements[0] = placement(1U, 1.F);
    publish();
    ASSERT_NE(rays.prepared_acceleration(), nullptr);
    EXPECT_FALSE(rays.prepared_acceleration()->trace_any(ray));
    EXPECT_EQ(rays.prepared_acceleration()->instances()[1].casts_shadows, 0U);
}

TEST(RendererGpuBvhGpu, MortonDisjointPosePatchesPreserveMergeRoots) {
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    auto const       shaders = test::shader_assets();
    RayAtlasRequest  request{
        .kind = RayAtlasKind::Unified,
        .settings = {.build = scene::RayBuildMethod::Morton, .traversal = scene::RayTraversalMethod::Binary, .gpu_binary = true},
        .shaders = shaders};
    std::array                    sources{make_mesh(4111), make_mesh(4097), make_mesh(17), make_mesh(53)};
    std::vector<RayInstanceInput> placements;
    for (auto const& mesh : sources)
        placements.push_back({.blas = build_ray_blas(mesh->vertices, mesh->indices, {}, request.settings.build), .animated = true});
    std::shared_ptr<RayBuildQueue::AtlasTicket> ticket;
    auto                                        initial = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(initial.buffers && initial.buffers->morton);
    EXPECT_EQ(initial.update.jobs, 8U);
    for (unsigned slot : {1U, 3U}) {
        auto pose = *sources[slot];
        pose.previous_pose_source = sources[slot];
        pose.deformation_active = pose.previous_pose_valid = true;
        for (auto& vertex : pose.vertices) {
            pose.previous_positions.push_back(vertex.position);
            vertex.position.x = -vertex.position.x;
            vertex.position.z += 8.F;
        }
        placements[slot].blas = placements[slot].blas->try_refit(pose);
        ASSERT_TRUE(placements[slot].blas);
    }
    request.previous = initial.buffers.get();
    auto next = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(next.buffers && next.buffers->gpu_refitted);
    ASSERT_EQ(next.update.action, RayAtlasAction::Range);
    EXPECT_EQ(next.update.jobs, 4U);
    EXPECT_EQ(next.buffers->gpu_roots, initial.buffers->gpu_roots);
    for (auto const* bound : {initial.buffers.get(), next.buffers.get()}) {
        GpuBvhResult tree{.nodes = bound->nodes, .node_count = bound->node_count, .roots = bound->gpu_roots, .compressed = {}};
        ASSERT_NO_FATAL_FAILURE(check_hits(device, *bound->atlas, tree));
    }
    request.previous = next.buffers.get();
    request.settings.build = scene::RayBuildMethod::Median;
    auto partitioned = resources.ray_geometry(placements, ticket, request);
    ASSERT_TRUE(partitioned.buffers);
    EXPECT_FALSE(partitioned.buffers->morton);
    EXPECT_EQ(partitioned.update.action, RayAtlasAction::Repack);
}

TEST(RendererGpuBvhGpu, AnimatedAtlasSlotRefits) {
    auto const shaders = test::shader_assets();
    using Traversal = scene::RayTraversalMethod;
    for (auto const& [method, split] : {std::pair{Traversal::Binary, false}, std::pair{Traversal::Binary, true},
                                        std::pair{Traversal::Compressed8, false}, std::pair{Traversal::Compressed8, true}}) {
        SCOPED_TRACE(static_cast<unsigned>(method));
        SCOPED_TRACE(split);
        graphics::Device              device(test::validation());
        RenderResources               resources(device);
        RayAtlasRequest               request{.kind = split ? RayAtlasKind::Deformed : RayAtlasKind::Unified,
                                              .settings = {.traversal = method, .gpu_binary = true},
                                              .shaders = shaders};
        std::array                    sources{make_mesh(1031), make_mesh(257), make_mesh(173), make_mesh(87), make_mesh(29)};
        std::vector<RayInstanceInput> placements;
        for (auto const& source : sources)
            placements.push_back({.blas = build_mesh(*source)});
        for (auto& row : placements) {
            row.deformed = split;
            row.animated = true;
        }
        std::shared_ptr<RayBuildQueue::AtlasTicket> ticket;
        auto                                        current = resources.ray_geometry(placements, ticket, request);
        ASSERT_TRUE(current.buffers);
        ASSERT_EQ(bool(current.buffers->compressed), method == Traversal::Compressed8);
        auto const initial = current.update;
        for (unsigned step = 0; step < 3; ++step) {
            // Single, disjoint then adjacent edits exercise both transfer
            // gaps and coalescing while keeping slots zero and four intact.
            std::vector<unsigned> changed{1U};
            if (step)
                changed.push_back(step == 1 ? 3U : 2U);
            std::size_t changed_bytes = 0;
            unsigned    jobs = 0;
            for (auto slot : changed) {
                auto& source = sources[slot];
                auto  pose = std::make_shared<assets::MeshAsset>(*source);
                pose->deformation_active = true;
                pose->previous_pose_valid = true;
                pose->previous_pose_source = source;
                pose->previous_positions.clear();
                for (auto& vertex : pose->vertices) {
                    pose->previous_positions.push_back(vertex.position);
                    vertex.position.z += float(slot);
                }
                auto& blas = placements[slot].blas;
                blas = blas->try_refit(*pose);
                ASSERT_TRUE(blas);
                EXPECT_EQ(blas->refit_count(), slot == 1 ? step + 1U : 1U);
                source = std::move(pose);
                changed_bytes += blas->triangle_count() * sizeof(RayGeometryTriangle);
                if (current.buffers->compressed)
                    for (auto range : current.buffers->compressed->partitions->intervals(slot))
                        jobs += range.end - range.first;
            }
            request.previous = current.buffers.get();
            RayGeometryBinding next;
            device.wait_idle();
            test::run_with_gpu_held(device, [&] {
                next = resources.ray_geometry(placements, ticket, request);
                EXPECT_FALSE(device.submission_complete(device.last_submission()));
            });
            ASSERT_TRUE(next.buffers && next.buffers->gpu_refitted);
            ASSERT_EQ(next.update.action, RayAtlasAction::Range);
            EXPECT_EQ(next.buffers->updated_slots, changed);
            if (current.buffers->compressed) {
                EXPECT_EQ(next.update.jobs, jobs);
                EXPECT_EQ(next.buffers->work.topology_bytes, 0U);
            } else {
                EXPECT_GT(next.buffers->work.topology_bytes, 0U);
                EXPECT_LT(next.buffers->work.topology_bytes, current.buffers->atlas->nodes().size_bytes());
            }
            // The first translation leaves previous positions unchanged.
            // Subsequent poses must replace them even for rigid motion.
            bool const shared = split && step == 0;
            auto const saved = shared ? current.buffers->attributes->GetDesc().Width : 0ULL;
            if (split)
                EXPECT_EQ(next.buffers->attributes.Get() == current.buffers->attributes.Get(), shared);
            EXPECT_EQ(next.update.overlap_bytes, 2 * initial.capacity_bytes - saved);
            if (shared)
                changed_bytes = changed_bytes / sizeof(RayGeometryTriangle) * ray_vertex_stride;
            EXPECT_EQ(next.update.upload_bytes, changed_bytes + next.buffers->work.topology_bytes);
            EXPECT_EQ(next.buffers->compressed, current.buffers->compressed);
            EXPECT_EQ(next.buffers->gpu_roots, current.buffers->gpu_roots);
            EXPECT_GT(next.update.jobs, 0U);
            EXPECT_LT(next.update.jobs, initial.jobs);
            EXPECT_LT(next.update.upload_bytes, initial.upload_bytes);
            // Static upload copies the prefix and suffix of each triangle stream.
            // The GPU seeds all node bytes before rebuilding the changed groups.
            auto const copied = current.buffers->nodes->GetDesc().Width + current.buffers->triangles->GetDesc().Width +
                                (split ? current.buffers->attributes->GetDesc().Width : 0U) - saved - changed_bytes;
            EXPECT_EQ(next.update.gpu_copy_bytes, copied);
            ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *next.buffers));
            ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *current.buffers));
            current = std::move(next);
        }
        device.wait_idle();
    }
}

TEST(RendererGpuBvhGpu, RigidAtlasRangeTransfers) {
    auto const shaders = test::shader_assets();
    for (auto method : {scene::RayTraversalMethod::Binary, scene::RayTraversalMethod::Compressed8}) {
        for (bool split : {false, true}) {
            SCOPED_TRACE(split);
            graphics::Device device(test::validation());
            RenderResources  resources(device);
            RayAtlasRequest  request{
                .kind = RayAtlasKind::Unified,
                .settings = {.build = scene::RayBuildMethod::Median, .traversal = method, .split_triangles = split, .gpu_binary = true},
                .shaders = shaders};
            // Median preserves node capacity when the edited triangles move.
            auto const build_fixed_capacity = [&](assets::MeshAsset const& mesh) {
                return build_ray_blas(mesh.vertices, mesh.indices, {}, request.settings.build);
            };
            auto                                        edit = make_mesh(257);
            std::vector<RayInstanceInput>               placements{{.blas = build_fixed_capacity(*make_mesh(1031))},
                                                                   {.blas = build_fixed_capacity(*edit)},
                                                                   {.blas = build_fixed_capacity(*make_mesh(173))}};
            std::shared_ptr<RayBuildQueue::AtlasTicket> ticket;
            auto                                        log = [&](std::string_view step, RayAtlasUpdateStats const& update) {
                std::cout << "Rigid atlas " << scene::ray_traversal_names[static_cast<unsigned>(method)] << " split=" << split
                          << " edit=" << step << " action=" << ray_atlas_action_name(update.action)
                          << " reason=" << ray_atlas_reason_name(update.reason) << " CPU_upload_B=" << update.upload_bytes
                          << " GPU_copy_B=" << update.gpu_copy_bytes << " overlap_payload_B=" << update.overlap_bytes
                          << " capacity_B=" << update.capacity_bytes << " retained_triangle_B=" << update.retained_bytes
                          << " jobs=" << update.jobs << '\n';
            };
            auto const initial = resources.ray_geometry(placements, ticket, request);
            ASSERT_TRUE(initial.buffers);
            log("initial", initial.update);
            request.previous = initial.buffers.get();
            auto const warm = resources.ray_geometry(placements, ticket, request);
            log("warm", warm.update);
            EXPECT_EQ(warm.update.action, RayAtlasAction::Reuse);
            EXPECT_EQ(warm.update.upload_bytes + warm.update.gpu_copy_bytes, 0U);
            ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *initial.buffers));

            // Keep triangle IDs and capacities stable while changing both a few
            // positions and their attributes. This is a new rigid BLAS, not a pose.
            for (unsigned index = 0; index < edit->vertices.size(); ++index) {
                if ((index / 3U) % 17U == 0U) {
                    edit->vertices[index].position.z += 4.F;
                    edit->vertices[index].color.x = .25F;
                }
            }
            placements[1].blas = build_fixed_capacity(*edit);
            request.defer = true;
            using Clock = std::chrono::steady_clock;
            auto const start = Clock::now();
            ASSERT_TRUE(resources.ray_geometry(placements, ticket, request).pending);
            request.defer = false;
            auto const range = resources.ray_geometry(placements, ticket, request);
            device.wait_idle();
            auto const elapsed = std::chrono::duration<double, std::micro>(Clock::now() - start);
            log("replace", range.update);
            auto const memory = device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::RayTracing);
            std::cout << "Rigid atlas overlap_ray_allocated_B=" << memory.allocated_bytes
                      << " peak_ray_allocated_B=" << memory.peak_allocated_bytes << '\n';
            ASSERT_TRUE(range.uploaded && range.background);
            ASSERT_EQ(range.update.action, RayAtlasAction::Range);
            EXPECT_EQ(range.update.reason, RayAtlasReason::None);
            EXPECT_LT(range.update.jobs, initial.update.jobs);
            EXPECT_GT(range.update.jobs, 0U);
            EXPECT_LT(range.update.upload_bytes, initial.update.upload_bytes);
            EXPECT_EQ(range.update.gpu_copy_bytes, initial.update.capacity_bytes - 257U * sizeof(RayGeometryTriangle));
            EXPECT_EQ(range.update.overlap_bytes, initial.update.capacity_bytes * 2U);
            EXPECT_EQ(range.buffers->gpu_roots, initial.buffers->gpu_roots);
            EXPECT_NE(range.buffers->nodes.Get(), initial.buffers->nodes.Get());
            EXPECT_FALSE(range.buffers->gpu_refitted);
            ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *range.buffers));
            ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *initial.buffers));

            auto full_request = request;
            full_request.range_updates = false;
            auto const start_full = Clock::now();
            auto const full = resources.ray_geometry(placements, ticket, full_request);
            device.wait_idle();
            auto const elapsed_full = std::chrono::duration<double, std::micro>(Clock::now() - start_full);
            std::cout << "Rigid atlas warm submit through completion async_range_us=" << elapsed.count()
                      << " direct_repack_us=" << elapsed_full.count() << '\n';
            log("control", full.update);
            EXPECT_EQ(full.update.action, RayAtlasAction::Repack);
            EXPECT_EQ(full.update.reason, RayAtlasReason::Forced);
            ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *full.buffers));
            auto const node_bytes = [&](auto const& binding) {
                return read_buffer<std::byte>(device, *binding.buffers->nodes.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            };
            EXPECT_TRUE(node_bytes(range) == node_bytes(full));

            request.previous = range.buffers.get();
            auto majority = placements;
            majority[0].blas = build_fixed_capacity(*make_mesh(1031));
            auto const costly = resources.ray_geometry(majority, ticket, request);
            log("majority", costly.update);
            EXPECT_EQ(costly.update.reason, RayAtlasReason::Payload);

            placements.push_back({.blas = build_fixed_capacity(*make_mesh(27))});
            auto const add = resources.ray_geometry(placements, ticket, request);
            log("add", add.update);
            EXPECT_EQ(add.update.reason, RayAtlasReason::Membership);
            request.previous = add.buffers.get();
            placements[1].blas = build_fixed_capacity(*make_mesh(302));
            auto const grow = resources.ray_geometry(placements, ticket, request);
            log("grow", grow.update);
            EXPECT_EQ(grow.update.reason, RayAtlasReason::Capacity);
            request.previous = grow.buffers.get();
            placements.pop_back();
            auto const remove = resources.ray_geometry(placements, ticket, request);
            log("remove", remove.update);
            EXPECT_EQ(remove.update.action, RayAtlasAction::Reuse);
            EXPECT_EQ(remove.update.retained_bytes, 27U * sizeof(RayGeometryTriangle));
            placements.erase(placements.begin());
            auto const compact = resources.ray_geometry(placements, ticket, request);
            log("compact", compact.update);
            EXPECT_EQ(compact.update.reason, RayAtlasReason::Fragmentation);
            EXPECT_EQ(compact.update.retained_bytes, 0U);
            ASSERT_NO_FATAL_FAILURE(check_atlas_payload(device, *compact.buffers));
        }
    }
}

TEST(RendererGpuBvhGpu, RigidAtlasPreservesQueuedViewsAndMaterials) {
    graphics::Device device(test::validation());
    auto const       shaders = test::shader_assets();
    for (auto method : {scene::RayTraversalMethod::Binary, scene::RayTraversalMethod::Compressed8}) {
        auto         resources = std::make_shared<RenderResources>(device);
        FrameOptions options;
        options.output = Output::PathReference;
        options.reference_bounces = 1U;
        options.reference_samples = 1U;
        options.ray_build.traversal = method;
        options.ray_build.gpu_binary = true;
        auto make_view = [&](std::shared_ptr<RenderResources> shared) {
            auto view = std::make_unique<Renderer>(device, shaders, std::move(shared), RendererLifetime::WaitForIdle,
                                                   options.ray_geometry_mode, options.ray_build);
            view->resize(96U, 64U);
            return view;
        };
        auto old = make_view(resources);
        auto current = make_view(resources);
        auto world = test::world();
        world.camera.position = {0, 0, -5};
        auto edited = test::section(22);
        edited.primitive = 5;
        edited.material.unlit = true;
        edited.material.double_sided = true;
        edited.material.base_color = {1, 0, 0};
        edited.material.emission = {1, 0, 0};
        auto duplicate = edited;
        duplicate.id = 23;
        duplicate.primitive = 7;
        duplicate.material.base_color = {0, 0, 1};
        duplicate.material.emission = {0, 0, 1};
        test::set_translation(duplicate, {1.5F, 0, 0});
        auto anchor = test::section(24, assets::PrimitiveKind::Sphere);
        test::set_translation(anchor, {-1.5F, 0, 0});
        world.sections = {edited, duplicate, anchor};
        auto const initial = test::publish(*old, world, true);
        ASSERT_GT(initial.ray_atlas_update.jobs, 1U);
        auto const shared = test::publish(*current, world, true);
        EXPECT_EQ(shared.ray_atlas_update.action, RayAtlasAction::Reuse);
        auto capture = [&](Renderer& view) {
            view.draw(world.camera, options);
            return view.capture_linear(options.output).pixels;
        };
        auto const     before = capture(*old);
        constexpr auto center = 4U * (32U * 96U + 48U);
        EXPECT_GT(before[center], before[center + 1U]);
        auto segment = [](Renderer& view) { return view.trace_shadow_segment({0, 0, -2}, {0, 0, -.4F}); };
        ASSERT_EQ(segment(*old).status, ShadowSegmentStatus::Blocked);
        EXPECT_EQ(segment(*old).entity, edited.id);
        EXPECT_EQ(segment(*old).primitive, edited.primitive);
        world.sections[0].material.base_color = {0, 1, 0};
        world.sections[0].material.emission = {0, 1, 0};
        auto const material = test::publish(*current, world, true);
        EXPECT_EQ(material.ray_atlas_update.action, RayAtlasAction::Reuse);
        EXPECT_EQ(material.ray_atlas_update.upload_bytes + material.ray_atlas_update.gpu_copy_bytes, 0U);
        auto const green = capture(*current);
        EXPECT_GT(green[center + 1U], green[center]);

        auto replacement = std::make_shared<assets::MeshAsset>(*edited.mesh);
        for (auto& vertex : replacement->vertices) {
            vertex.position.x += .15F;
            if (vertex.position.z < 0.F)
                vertex.position.z += .25F;
        }
        replacement->min.x += .15F;
        replacement->max.x += .15F;
        replacement->min.z += .25F;
        world.sections[0].mesh = world.sections[1].mesh = replacement;
        std::swap(world.sections[0], world.sections[2]);
        old->reset_surface_history();
        old->draw(world.camera, options, FrameExecution::Queued);
        auto const changed = test::publish(*current, world, true);
        ASSERT_EQ(changed.ray_atlas_update.action, RayAtlasAction::Range);
        ASSERT_LT(changed.ray_atlas_update.jobs, initial.ray_atlas_update.jobs);
        auto const changed_color = capture(*current);
        EXPECT_TRUE(before == old->capture_linear(options.output).pixels);
        EXPECT_FALSE(green == changed_color);
        EXPECT_EQ(segment(*old).status, ShadowSegmentStatus::Blocked);
        EXPECT_EQ(segment(*current).status, ShadowSegmentStatus::Clear);
        auto const rows = current->ray_mesh_layouts();
        auto const row = std::ranges::find(rows, 2U, &RayMeshLayout::placements);
        ASSERT_NE(row, rows.end());
        ASSERT_EQ(row->owners.size(), 2U);
        EXPECT_TRUE(
            std::ranges::any_of(row->owners, [&](auto owner) { return owner.entity == edited.id && owner.primitive == edited.primitive; }));
        EXPECT_TRUE(std::ranges::any_of(
            row->owners, [&](auto owner) { return owner.entity == duplicate.id && owner.primitive == duplicate.primitive; }));

        auto       control = make_view({});
        auto const full = test::publish(*control, world, true);
        ASSERT_EQ(full.ray_atlas_update.action, RayAtlasAction::Repack);
        EXPECT_TRUE(changed_color == capture(*control));
        options.output = Output::Normals;
        options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
        current->draw(world.camera, options);
        control->draw(world.camera, options);
        EXPECT_TRUE(current->capture_surface_ids().pixels == control->capture_surface_ids().pixels);
        auto const blocked = current->trace_shadow_segment({0, 0, -2}, {0, 0, 1});
        auto const full_hit = control->trace_shadow_segment({0, 0, -2}, {0, 0, 1});
        ASSERT_EQ(blocked.status, ShadowSegmentStatus::Blocked);
        EXPECT_EQ(blocked.entity, full_hit.entity);
        EXPECT_EQ(blocked.source_triangle, full_hit.source_triangle);
        std::cout << "Rigid atlas material-only upload_B=" << material.ray_atlas_update.upload_bytes
                  << " replacement jobs=" << changed.ray_atlas_update.jobs << "/" << full.ray_atlas_update.jobs
                  << " overlap_payload_B=" << changed.ray_atlas_update.overlap_bytes << '\n';
    }
}
} // namespace
