#include "engine/renderer/transport/gpu_bvh.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <cstring>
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

struct CompressedSubmission {
    ComPtr<ID3D12RootSignature>               root;
    ComPtr<ID3D12PipelineState>               pipeline;
    ComPtr<ID3D12Resource>                    triangles, nodes, scratch, fallback, staging, predecessor;
    std::shared_ptr<CompressedTopology const> topology;
    std::shared_ptr<graphics::GpuTimestamps>  timings;
};

// Copy first and rebuild only selected jobs. The old atlas remains readable
// by prior and later submissions and can be released independently.
void seed_nodes(ID3D12GraphicsCommandList& list, ID3D12Resource& target, ID3D12Resource& source) {
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto read = D3D12_RESOURCE_STATE_COPY_SOURCE;
    graphics::Device::transition(list, source, sampled, read);
    graphics::Device::transition(list, target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyBufferRegion(&target, 0, &source, 0, target.GetDesc().Width);
    graphics::Device::transition(list, source, read, sampled);
}

// Each dispatch consumes only the preceding level's roots. A group can
// sort 1024 four-triangle leaves, or reduce up to 1024 finished trees.
struct BuildPlan {
    static constexpr unsigned fanout = 1024U;
    static constexpr unsigned block_size = 4U * fanout;
    struct Range {
        unsigned mesh_root, first_job, count;
        bool     selected;
    };
    std::vector<MeshBuild> jobs;
    std::vector<unsigned>  levels;

    BuildPlan(PackedRayGeometry const& atlas, GpuBvhResult& output, std::span<unsigned const> slots) {
        if (!slots.empty() &&
            (slots.back() >= atlas.meshes().size() || std::ranges::adjacent_find(slots, std::greater_equal{}) != slots.end()))
            throw std::invalid_argument("Invalid Morton update slots.");
        unsigned slot = 0;
        jobs.reserve(atlas.meshes().size());
        std::vector<Range> ranges;
        unsigned           first = 0U;
        for (auto const& mesh : atlas.meshes()) {
            // Reserve every output interval in original level order. Compact
            // only the jobs, whose merge links index the uploaded job list.
            bool const selected = slots.empty() || std::ranges::binary_search(slots, slot);
            ++slot;
            auto const& bounds = mesh->nodes().front();
            auto const  count = static_cast<unsigned>(mesh->triangles().size());
            auto const  start = static_cast<unsigned>(jobs.size());
            auto const  base = output.node_count;
            auto const  groups = (count + block_size - 1U) / block_size;
            if (!selected)
                output.node_count += 2U * ((count + 3U) / 4U) - groups;
            else
                for (unsigned offset = 0; offset < count; offset += block_size) {
                    auto const size = std::min(block_size, count - offset);
                    jobs.push_back({bounds.minimum, first + offset, bounds.maximum, size, output.node_count});
                    output.node_count += 2U * ((size + 3U) / 4U) - 1U;
                }

            if (groups == 1U)
                output.roots.emplace(atlas.root(*mesh), base);
            else
                ranges.push_back({atlas.root(*mesh), start, groups, selected});
            first += count;
        }
        levels.push_back(static_cast<unsigned>(jobs.size()));
        while (!ranges.empty()) {
            std::vector<Range> next;
            for (auto const& range : ranges) {
                auto const start = static_cast<unsigned>(jobs.size());
                auto const base = output.node_count;
                auto const groups = (range.count + fanout - 1U) / fanout;
                if (!range.selected)
                    output.node_count += range.count - groups;
                else
                    for (unsigned offset = 0; offset < range.count; offset += fanout) {
                        auto const size = std::min(fanout, range.count - offset);
                        auto const child = range.first_job + offset;
                        auto const root = size == 1U ? jobs[child].root : output.node_count;
                        jobs.push_back({{}, child, {}, size, root});
                        output.node_count += size - 1U;
                    }

                if (groups == 1U)
                    output.roots.emplace(range.mesh_root, base);
                else
                    next.push_back({range.mesh_root, start, groups, range.selected});
            }
            levels.push_back(static_cast<unsigned>(jobs.size()));
            ranges = std::move(next);
        }
    }
};
} // namespace

GpuBvhBuilder::GpuBvhBuilder(graphics::Device& device, std::filesystem::path const& shaders) : device_(device) {
    std::array<D3D12_ROOT_PARAMETER, 8> parameters{};
    for (unsigned index = 0U; index < 5U; ++index) {
        parameters[index].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[index].Descriptor.ShaderRegister = 4U + index;
    }
    parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[6].Constants.RegisterSpace = 4U;
    parameters[6].Constants.Num32BitValues = 4U;
    parameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[7].Descriptor.ShaderRegister = 1U;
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
    auto const compressed_shader = graphics::load_shader(shaders / "BuildCompressedBvh.dxil");
    pipeline.CS = {compressed_shader.data(), compressed_shader.size()};
    check(device.native().CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&compressed_pipeline_)), "Create compressed GPU BVH builder");
}

GpuBvhResult GpuBvhBuilder::build(PackedRayGeometry const& atlas, ID3D12Resource& triangles, bool split, ID3D12Resource* previous_nodes,
                                  RayPartitions const* partitions, std::span<unsigned const> morton_slots) const {
    if (!morton_slots.empty() && (partitions || !previous_nodes))
        throw std::invalid_argument("Morton patches require the preceding Morton atlas.");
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
        result.work.topology_bytes = std::span(partitions->jobs).size_bytes() + std::span(partitions->words).size_bytes();
        levels = partitions->levels;
    } else {
        BuildPlan plan(atlas, result, morton_slots);
        jobs = device_.upload(std::as_bytes(std::span(plan.jobs)));
        result.work.topology_bytes = std::span(plan.jobs).size_bytes();
        levels = std::move(plan.levels);
    }
    auto const bytes = result.node_count * sizeof(RayBvhNode);
    bool const patch = (partitions && partitions->partial) || !morton_slots.empty();
    if (patch && !previous_nodes)
        throw std::invalid_argument("Partial partitions require the preceding GPU atlas.");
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
    if (patch) {
        seed_nodes(list, *result.nodes.Get(), *previous_nodes);
        // Preserve the leaf permutation only for compatible pose updates.
        if (partitions || !atlas.meshes()[morton_slots.front()]->refit_count())
            previous_nodes = nullptr;
    }
    if (previous_nodes) {
        graphics::Device::transition(list, *previous_nodes, sampled, read);
    }
    graphics::Device::transition(list, *result.nodes.Get(), patch ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON, write);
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
            tajs::graphics::Device::order_uav(list, result.nodes.Get(), D3D12_BARRIER_SYNC_COMPUTE_SHADING);
        }
        while (first < end) {
            auto const       groups = std::min(end - first, static_cast<unsigned>(D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION));
            std::array const controls{stride, previous_nodes ? 1U : 0U, first, merge ? 1U : 0U};
            list.SetComputeRoot32BitConstants(6U, 4U, controls.data(), 0U);
            list.Dispatch(groups, 1U, 1U);
            ++result.work.dispatches;
            result.work.jobs += groups;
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

GpuBvhResult GpuBvhBuilder::build_compressed(PackedRayGeometry const& atlas, ID3D12Resource& triangles, bool split,
                                             std::shared_ptr<CompressedPartitions const> plan,
                                             std::shared_ptr<CompressedTopology const> previous, bool measure,
                                             std::optional<CompressedPatch> patch) const {
    using graphics::Device;
    using graphics::create_buffer;
    constexpr auto state = D3D12_RESOURCE_STATE_COMMON;
    constexpr auto copy = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto group = graphics::MemorySubsystem::RayTracing;
    unsigned const stride = split ? ray_vertex_stride : sizeof(RayGeometryTriangle);
    if (!plan || plan->meshes.size() != atlas.meshes().size() || !gpu_bvh_supported(atlas) ||
        triangles.GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || triangles.GetDesc().Width < atlas.triangles().size() * stride ||
        (previous && previous->partitions != plan) ||
        (patch && (patch->slots.empty() || !previous || !patch->predecessor || patch->predecessor == &triangles ||
                   patch->predecessor->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                   patch->predecessor->GetDesc().Width != plan->node_count * sizeof(RayBvhNode)))) {
        throw std::invalid_argument("Compressed BVH build requires matching partitions and triangle storage.");
    }
    GpuBvhResult result;
    result.node_count = plan->node_count;
    for (auto const& mesh : plan->meshes)
        result.roots.emplace(mesh.source, mesh.root);
    result.nodes = create_buffer(device_.native(), result.node_count * sizeof(RayBvhNode), D3D12_HEAP_TYPE_DEFAULT, state,
                                 L"Compressed mesh BLAS", group, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto owner = std::make_shared<CompressedSubmission>();
    owner->root = root_;
    owner->pipeline = compressed_pipeline_;
    owner->triangles = &triangles;
    owner->nodes = result.nodes;
    std::vector<std::vector<CompressedPartitions::Interval>> ranges;
    if (patch) {
        owner->predecessor = patch->predecessor;
        for (auto slot : patch->slots) {
            auto chain = plan->intervals(slot);
            if (ranges.size() < chain.size())
                ranges.resize(chain.size());
            for (std::size_t level = 0; level < chain.size(); ++level) {
                auto& row = ranges[level];
                auto  interval = chain[level];
                if (!row.empty() && row.back().end == interval.first)
                    row.back().end = interval.end;
                else
                    row.push_back(interval);
            }
        }
    } else {
        unsigned begin = 0;
        for (auto end : plan->levels) {
            ranges.push_back({{begin, end}});
            begin = end;
        }
    }
    if (!patch && plan->fallback_nodes) {
        auto const fallback = plan->fallback(atlas);
        auto const bytes = std::as_bytes(std::span(fallback));
        owner->fallback = device_.upload(bytes);
        result.work.node_upload_bytes = bytes.size();
    }

    static_assert(sizeof(CompressedPartitions::Job) == 4U * sizeof(unsigned));
    if (previous) {
        result.compressed = std::move(previous);
    } else {
        auto topology = std::make_shared<CompressedTopology>();
        topology->partitions = plan;
        if (!plan->jobs.empty()) {
            auto const             jobs = std::as_bytes(std::span(plan->jobs));
            auto const             children = std::as_bytes(std::span(plan->children));
            std::vector<std::byte> bytes(jobs.size() + children.size());
            std::memcpy(bytes.data(), jobs.data(), jobs.size());
            std::memcpy(bytes.data() + jobs.size(), children.data(), children.size());
            owner->staging = device_.upload(bytes);
            result.work.topology_bytes = bytes.size();
            topology->words =
                create_buffer(device_.native(), bytes.size(), D3D12_HEAP_TYPE_DEFAULT, state, L"Compressed mesh partitions", group);
        }
        result.compressed = std::move(topology);
    }
    owner->topology = result.compressed;
    if (measure && device_.timestamp_frequency() && graphics::graphics_diagnostics_options().gpu_timestamps) {
        result.timings = std::make_shared<graphics::GpuTimestamps>(device_, 2U);
        owner->timings = result.timings;
    }
    if (!plan->jobs.empty()) {
        result.work.scratch_bytes = plan->jobs.size() * sizeof(DirectX::XMFLOAT3);
        owner->scratch = create_buffer(device_.native(), result.work.scratch_bytes, D3D12_HEAP_TYPE_DEFAULT, state,
                                       L"Compressed group maxima", group, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    }

    auto& list = device_.begin();
    device_.retain_recording_owner(owner);
    auto node_state = state;
    if (owner->timings)
        owner->timings->stamp(list, 0U);
    if (owner->predecessor) {
        seed_nodes(list, *result.nodes.Get(), *owner->predecessor.Get());
        node_state = copy;
    } else if (owner->fallback) {
        Device::transition(list, *result.nodes.Get(), state, copy);
        list.CopyBufferRegion(result.nodes.Get(), 0, owner->fallback.Get(), 0, result.work.node_upload_bytes);
        node_state = copy;
    }
    if (owner->staging) {
        auto& words = *result.compressed->words.Get();
        Device::transition(list, words, state, copy);
        list.CopyBufferRegion(&words, 0, owner->staging.Get(), 0, result.work.topology_bytes);
        Device::transition(list, words, copy, read);
    }
    if (owner->timings)
        owner->timings->stamp(list, 1U);
    if (owner->scratch) {
        auto& words = *result.compressed->words.Get();
        Device::transition(list, triangles, sampled, read);
        Device::transition(list, *owner->scratch.Get(), state, write);
        Device::transition(list, *result.nodes.Get(), node_state, write);
        node_state = write;
        list.SetComputeRootSignature(root_.Get());
        list.SetPipelineState(owner->pipeline.Get());
        list.SetComputeRootShaderResourceView(1U, triangles.GetGPUVirtualAddress());
        list.SetComputeRootShaderResourceView(4U, words.GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(5U, result.nodes->GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(7U, owner->scratch->GetGPUVirtualAddress());

        // Eight jobs per group. Children at each level publish both the exact
        // origin in the final atlas and the exact maximum in temporary storage.
        constexpr unsigned batch = 8U;
        constexpr unsigned limit = batch * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
        for (auto level = ranges.size(); level > 0U; --level) {
            if (level != ranges.size()) {
                tajs::graphics::Device::order_uav(list, nullptr, D3D12_BARRIER_SYNC_COMPUTE_SHADING);
            }
            for (auto const range : ranges[level - 1U]) {
                auto const end = range.end;
                for (auto first = range.first; first < end;) {
                    auto const       count = std::min(end - first, limit);
                    std::array const controls{stride, 4U * static_cast<unsigned>(plan->jobs.size()), first, first + count};
                    list.SetComputeRoot32BitConstants(6U, 4U, controls.data(), 0U);
                    list.Dispatch((count + batch - 1U) / batch, 1U, 1U);
                    ++result.work.dispatches;
                    result.work.jobs += count;
                    first += count;
                }
            }
        }
        Device::transition(list, triangles, read, sampled);
    }
    Device::transition(list, *result.nodes.Get(), node_state, sampled);
    if (owner->timings) {
        owner->timings->stamp(list, 2U);
        owner->timings->resolve(list);
    }
    device_.submit(false);
    return result;
}
} // namespace tajs::renderer
