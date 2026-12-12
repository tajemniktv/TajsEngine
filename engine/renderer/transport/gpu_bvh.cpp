#include "engine/renderer/transport/gpu_bvh.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using graphics::check;
using Microsoft::WRL::ComPtr;

struct MeshBuild {
    DirectX::XMFLOAT3 minimum;
    std::uint32_t     first;
    DirectX::XMFLOAT3 maximum;
    std::uint32_t     count;
    std::uint32_t     root;
};
static_assert(sizeof(MeshBuild) == 36 && offsetof(MeshBuild, first) == 12 && offsetof(MeshBuild, maximum) == 16 &&
              offsetof(MeshBuild, count) == 28 && offsetof(MeshBuild, root) == 32);
static_assert(sizeof(RayPartitions::Job) == 20 && offsetof(RayPartitions::Job, root_split) == 16);
static_assert(offsetof(RayGeometryTriangle, b) == 16 && offsetof(RayGeometryTriangle, c) == 32);
static_assert(offsetof(RayBvhNode, left_or_first) == 12 && offsetof(RayBvhNode, maximum) == 16 &&
              offsetof(RayBvhNode, right_or_count) == 28);

struct Submission {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12Resource>      meshes, triangles, previous, nodes, partitions;
};

// Each dispatch consumes only the preceding level's roots. A group can
// sort 1024 four-triangle leaves, or reduce up to 1024 finished trees.
struct BuildPlan {
    static constexpr unsigned fanout = 1024U;
    static constexpr unsigned block_size = 4U * fanout;
    struct Range {
        unsigned mesh_root, first_job, count;
    };
    std::vector<MeshBuild> jobs;
    std::vector<unsigned>  levels;

    BuildPlan(PackedRayGeometry const& atlas, GpuBvhResult& output) {
        jobs.reserve(atlas.meshes().size());
        std::vector<Range> ranges;
        unsigned           first = 0U;
        for (auto const& mesh : atlas.meshes()) {
            auto const& bounds = mesh->nodes().front();
            auto const  count = static_cast<unsigned>(mesh->triangles().size());
            auto const  start = static_cast<unsigned>(jobs.size());
            for (unsigned offset = 0; offset < count; offset += block_size) {
                auto const size = std::min(block_size, count - offset);
                jobs.push_back({bounds.minimum, first + offset, bounds.maximum, size, output.node_count});
                output.node_count += 2U * ((size + 3U) / 4U) - 1U;
            }
            auto const groups = static_cast<unsigned>(jobs.size()) - start;
            if (groups == 1U)
                output.roots.emplace(atlas.root(*mesh), jobs[start].root);
            else
                ranges.push_back({atlas.root(*mesh), start, groups});
            first += count;
        }
        levels.push_back(static_cast<unsigned>(jobs.size()));
        while (!ranges.empty()) {
            std::vector<Range> next;
            for (auto const& range : ranges) {
                auto const start = static_cast<unsigned>(jobs.size());
                for (unsigned offset = 0; offset < range.count; offset += fanout) {
                    auto const size = std::min(fanout, range.count - offset);
                    auto const child = range.first_job + offset;
                    auto const root = size == 1U ? jobs[child].root : output.node_count;
                    jobs.push_back({{}, child, {}, size, root});
                    output.node_count += size - 1U;
                }
                auto const groups = static_cast<unsigned>(jobs.size()) - start;
                if (groups == 1U)
                    output.roots.emplace(range.mesh_root, jobs[start].root);
                else
                    next.push_back({range.mesh_root, start, groups});
            }
            levels.push_back(static_cast<unsigned>(jobs.size()));
            ranges = std::move(next);
        }
    }
};
} // namespace

bool gpu_bvh_supported(PackedRayGeometry const& atlas) {
    // ByteAddressBuffer offsets are uints. This also keeps every absolute
    // triangle and node index below the high bit used to tag alternate roots.
    return !atlas.meshes().empty() && atlas.triangles().size_bytes() <= std::numeric_limits<std::uint32_t>::max() &&
           std::ranges::all_of(atlas.meshes(), [](auto const& mesh) { return !mesh->triangles().empty(); });
}

bool gpu_bvh_can_refit(PackedRayGeometry const& previous, PackedRayGeometry const& current) {
    return gpu_bvh_supported(current) && std::ranges::equal(previous.meshes(), current.meshes(), [](auto const& before, auto const& after) {
               // A fresh CPU build (including a quality or topology reset) must also
               // discard the GPU ordering. try_refit checks the mesh index stream.
               return before == after ||
                      (after->refit_count() == before->refit_count() + 1U && before->build_method() == after->build_method() &&
                       std::ranges::equal(before->triangles(), after->triangles(), {}, &RayGeometryTriangle::source_triangle,
                                          &RayGeometryTriangle::source_triangle));
           });
}

GpuBvhBuilder::GpuBvhBuilder(graphics::Device& device, std::filesystem::path const& shaders) : device_(device) {
    std::array<D3D12_ROOT_PARAMETER, 7> parameters{};
    for (unsigned index = 0U; index < 5U; ++index) {
        parameters[index].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[index].Descriptor.ShaderRegister = 4U + index;
    }
    parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[6].Constants.RegisterSpace = 4U;
    parameters[6].Constants.Num32BitValues = 4U;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = static_cast<unsigned>(parameters.size());
    description.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized, errors;
    check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize GPU BVH root");
    check(device.native().CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
          "Create GPU BVH root");
    auto const                        shader = graphics::load_shader(shaders / "BuildGpuBvh.dxil");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = root_.Get();
    pipeline.CS = {shader.data(), shader.size()};
    check(device.native().CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)), "Create GPU BVH builder");
    auto const partition_shader = graphics::load_shader(shaders / "BuildPartitionedBvh.dxil");
    pipeline.CS = {partition_shader.data(), partition_shader.size()};
    check(device.native().CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&partition_pipeline_)), "Create partitioned GPU BVH builder");
}

GpuBvhResult GpuBvhBuilder::build(PackedRayGeometry const& atlas, ID3D12Resource& triangles, bool split, ID3D12Resource* previous_nodes,
                                  RayPartitions const* partitions) const {
    unsigned const stride = split ? ray_vertex_stride : sizeof(RayGeometryTriangle);
    if (!gpu_bvh_supported(atlas) || triangles.GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
        triangles.GetDesc().Width < atlas.triangles().size() * stride) {
        throw std::invalid_argument("GPU BVH build requires a supported atlas and matching triangle buffer.");
    }

    GpuBvhResult           result;
    ComPtr<ID3D12Resource> jobs, words;
    std::vector<unsigned>  levels;
    if (partitions) {
        if (partitions->words.empty() || partitions->levels.empty() || partitions->levels.back() != partitions->jobs.size())
            throw std::invalid_argument("A GPU partition build requires complete mesh partitions.");
        result.node_count = static_cast<unsigned>(atlas.nodes().size());
        for (auto const& mesh : atlas.meshes()) {
            auto const root = atlas.root(*mesh);
            result.roots.emplace(root, root);
        }
        jobs = device_.upload(std::as_bytes(std::span(partitions->jobs)));
        words = device_.upload(std::as_bytes(std::span(partitions->words)));
        levels = partitions->levels;
    } else {
        BuildPlan plan(atlas, result);
        jobs = device_.upload(std::as_bytes(std::span(plan.jobs)));
        levels = std::move(plan.levels);
    }
    auto const bytes = result.node_count * sizeof(RayBvhNode);
    if (previous_nodes && (previous_nodes == &triangles || previous_nodes->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                           previous_nodes->GetDesc().Width != bytes)) {
        throw std::invalid_argument("GPU BVH refit requires a matching previous node buffer.");
    }
    result.nodes =
        graphics::create_buffer(device_.native(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, L"GPU binary BLAS",
                                graphics::MemorySubsystem::RayTracing, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto const owner = std::make_shared<Submission>(
        Submission{root_, partitions ? partition_pipeline_ : pipeline_, jobs, &triangles, previous_nodes, result.nodes, words});
    auto& list = device_.begin();
    device_.retain_recording_owner(owner);
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    graphics::Device::transition(list, triangles, sampled, read);
    if (previous_nodes) {
        graphics::Device::transition(list, *previous_nodes, sampled, read);
    }
    graphics::Device::transition(list, *result.nodes.Get(), D3D12_RESOURCE_STATE_COMMON, write);
    list.SetComputeRootSignature(root_.Get());
    list.SetPipelineState(owner->pipeline.Get());
    list.SetComputeRootShaderResourceView(0U, owner->meshes->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(1U, triangles.GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(2U, previous_nodes ? previous_nodes->GetGPUVirtualAddress() : triangles.GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(3U, jobs->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(4U, words ? words->GetGPUVirtualAddress() : jobs->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(5U, result.nodes->GetGPUVirtualAddress());
    unsigned first = 0U;
    for (unsigned const end : levels) {
        bool const merge = first != 0U;
        if (merge) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            barrier.UAV.pResource = result.nodes.Get();
            list.ResourceBarrier(1, &barrier);
        }
        while (first < end) {
            auto const       groups = std::min(end - first, static_cast<unsigned>(D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION));
            std::array const controls{stride, previous_nodes ? 1U : 0U, first, merge ? 1U : 0U};
            list.SetComputeRoot32BitConstants(6U, 4U, controls.data(), 0U);
            list.Dispatch(groups, 1U, 1U);
            first += groups;
        }
    }
    graphics::Device::transition(list, *result.nodes.Get(), write, sampled);
    if (previous_nodes) {
        graphics::Device::transition(list, *previous_nodes, read, sampled);
    }
    graphics::Device::transition(list, triangles, read, sampled);
    device_.submit(false);
    return result;
}
} // namespace tajs::renderer
