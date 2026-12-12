#include "tests/support/graphics.h"

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <numeric>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using Microsoft::WRL::ComPtr;

constexpr unsigned query_count = 259; // Four full groups of 64 lanes and a partial group.
constexpr unsigned modes = 5;
constexpr unsigned invalid = std::numeric_limits<unsigned>::max();

struct Query {
    DirectX::XMFLOAT3 origin;
    float             minimum;
    DirectX::XMFLOAT3 direction;
    float             maximum;
};
static_assert(sizeof(Query) == 32);

auto layered_mesh() {
    // All depth layers overlap for the central rays. The first descent needs
    // more than two pending items, even though the closest hit later prunes most.
    std::vector<assets::MeshVertex> vertices;
    std::vector<std::uint32_t>      indices;
    for (unsigned i = 0; i < 128; ++i) {
        float const z = .25F * static_cast<float>((i * 73U) % 128U);
        vertices.push_back({.position = {-4, -3, z}});
        vertices.push_back({.position = {4, -3, z}});
        vertices.push_back({.position = {0, 3, z}});
        indices.insert(indices.end(), {3U * i, 3U * i + 1U, 3U * i + 2U});
    }
    return build_ray_blas(vertices, indices);
}

auto make_queries() {
    std::array<Query, query_count> queries{};
    for (unsigned i = 0; i < query_count; ++i) {
        bool const reverse = (i & 1U) != 0;
        auto&      query = queries[i];
        query = {{i % 17U == 0 ? 9.F : .375F, -.25F, reverse ? 33.F : -1.F},
                 i % 7U == 0 ? 3.125F : 0.F,
                 {i % 3U == 0 ? 0.F
                  : (i & 2U)  ? -.015625F
                              : .015625F,
                  (i & 4U) ? -.0078125F : .0078125F, reverse ? -1.F : 1.F},
                 i % 11U == 0 ? .5F : 50.F};
        query.minimum = std::min(query.minimum, query.maximum);
    }
    return queries;
}

ComPtr<ID3D12RootSignature> traversal_root(graphics::Device& device) {
    std::array<D3D12_ROOT_PARAMETER, 6> parameters{};
    constexpr std::array<unsigned, 4>   registers{4, 5, 3, 117};
    for (std::size_t i = 0; i < registers.size(); ++i) {
        parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[i].Descriptor.ShaderRegister = registers[i];
    }
    parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[4].Constants = {.ShaderRegister = 3, .RegisterSpace = 0, .Num32BitValues = 1};
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 1;
    parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[5].DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = static_cast<unsigned>(parameters.size());
    description.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized, error;
    graphics::check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
                    "Serialize traversal test root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create traversal test root");
    return root;
}

auto dispatch(graphics::Device& device, RayBlas const& mesh, std::span<Query const> queries) {
    auto const                 nodes = mesh.nodes();
    std::vector<std::uint32_t> parents(nodes.size(), invalid);
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
        if ((nodes[i].right_or_count & ray_bvh_leaf_flag) == 0) {
            parents[nodes[i].left_or_first] = i;
            parents[nodes[i].right_or_count] = i;
        }
    }
    std::array const         inputs{device.upload(std::as_bytes(queries)), device.upload(std::as_bytes(std::span(parents))),
                                    device.upload(std::as_bytes(mesh.triangles())), device.upload(std::as_bytes(nodes))};
    graphics::DescriptorHeap heap(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                  L"Ray traversal test");
    auto output = graphics::create_texture_2d(device.native(), query_count, 4U * modes, DXGI_FORMAT_R32G32B32A32_UINT,
                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device.native().CreateUnorderedAccessView(output.Get(), nullptr, &view, heap.cpu(0));
    auto const root = traversal_root(device);
    auto const pipeline = test::compute_pipeline(device, *root.Get(), test::shader_assets() / "ValidateRayTraversal.dxil");
    auto&      list = device.begin();
    auto*      native_heap = heap.native();
    list.SetDescriptorHeaps(1, &native_heap);
    list.SetComputeRootSignature(root.Get());
    for (unsigned i = 0; i < inputs.size(); ++i) {
        list.SetComputeRootShaderResourceView(i, inputs[i]->GetGPUVirtualAddress());
    }
    list.SetComputeRoot32BitConstant(4, query_count, 0);
    list.SetComputeRootDescriptorTable(5, heap.gpu(0));
    list.SetPipelineState(pipeline.Get());
    list.Dispatch((query_count + 63U) / 64U, modes, 2U);
    device.submit(true);
    return device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

TEST(RendererRayTraversalGpu, MatchedQueries) {
    graphics::Device device(test::use_warp(), test::validation());
    auto const       mesh = layered_mesh();
    auto const       queries = make_queries();
    auto const       bytes = dispatch(device, *mesh, queries);
    using Pixel = std::array<std::uint32_t, 4>;
    ASSERT_EQ(bytes.size(), query_count * 4U * modes * sizeof(Pixel));
    auto const pixel = [&](unsigned index, unsigned row) { return test::read_pixel<Pixel>(bytes, index + row * query_count); };

    DirectX::XMFLOAT4X4 identity;
    DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
    RayAcceleration  cpu;
    std::array const instances{RayInstanceInput{mesh, identity}};
    cpu.set_instances(instances);
    auto const octant = [&](unsigned index) {
        auto const d = queries[index].direction;
        return (d.x < 0 ? 1U : 0U) | (d.y < 0 ? 2U : 0U) | (d.z < 0 ? 4U : 0U);
    };
    std::array<unsigned, query_count> order;
    std::iota(order.begin(), order.end(), 0U);
    for (unsigned base = 0; base < query_count; base += 64U) {
        std::ranges::stable_sort(std::span(order).subspan(base, std::min(64U, query_count - base)), {}, octant);
    }

    std::array<unsigned, 2> overflow{}, expanded{}, reordered{};
    unsigned                hits = 0;
    for (unsigned i = 0; i < query_count; ++i) {
        SCOPED_TRACE(i);
        auto const& q = queries[i];
        auto const  expected = cpu.trace_nearest({q.origin, q.direction, q.minimum, q.maximum});
        auto const  nearest = pixel(i, 0U);
        EXPECT_EQ(nearest[0] != invalid, expected.has_value());
        if (expected) {
            ++hits;
            EXPECT_EQ(nearest[0], cpu.triangle(*expected).source_triangle);
            EXPECT_FLOAT_EQ(std::bit_cast<float>(nearest[1]), expected->distance);
            EXPECT_NEAR(std::bit_cast<float>(nearest[2]), expected->barycentrics.x, 1.e-6F);
            EXPECT_NEAR(std::bit_cast<float>(nearest[3]), expected->barycentrics.y, 1.e-6F);
        }
        for (unsigned any = 0; any < 2; ++any) {
            unsigned const base = 2U * modes * any;
            auto const     baseline = pixel(i, base);
            EXPECT_EQ(baseline[0] != invalid, expected.has_value());
            for (unsigned mode = 1; mode < modes; ++mode) {
                SCOPED_TRACE(mode);
                unsigned const row = base + 2U * mode;
                EXPECT_EQ(pixel(i, row), baseline);
                auto const counters = pixel(i, row + 1);
                if (mode == 1) {
                    overflow[any] += counters[0];
                } else if (mode == 3) {
                    expanded[any] += counters[2];
                } else if (mode == 4) {
                    ASSERT_LT(counters[3], query_count);
                    EXPECT_EQ(order[counters[3]], i);
                    reordered[any] += counters[3] != i ? 1U : 0U;
                }
            }
        }
    }
    EXPECT_GT(hits, 0U);
    EXPECT_LT(hits, query_count);
    for (unsigned any = 0; any < 2; ++any) {
        EXPECT_GT(overflow[any], 0U);
        EXPECT_GT(expanded[any], 0U);
        EXPECT_GT(reordered[any], 0U);
    }
}
} // namespace
