#include "tests/support/graphics.h"

#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/transport/gpu_bvh.h"
#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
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
    if (split) {
        for (auto const& triangle : atlas.triangles()) {
            auto const bytes = std::as_bytes(std::span(&triangle, 1U)).first(ray_vertex_stride);
            positions.insert(positions.end(), bytes.begin(), bytes.end());
        }
    }
    graphics::StaticBufferUpload const upload{.bytes = split ? std::span<std::byte const>(positions) : std::as_bytes(atlas.triangles()),
                                              .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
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
    auto const triangles = device.upload(std::as_bytes(atlas.triangles()));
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
    graphics::Device    device(test::use_warp(), test::validation());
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
    graphics::Device        device(test::use_warp(), test::validation());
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
    graphics::Device        device(test::use_warp(), test::validation());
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
    graphics::Device        device(test::use_warp(), test::validation());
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
} // namespace
