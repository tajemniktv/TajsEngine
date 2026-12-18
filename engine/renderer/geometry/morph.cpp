#include "engine/renderer/geometry/render_resources.h"
#include <algorithm>
#include <cstring>
#include "engine/graphics/d3d12/device.h"
#include "engine/renderer/visibility/indirect_draws.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/shaders/bytecode.h"

namespace tajs::renderer {
using Microsoft::WRL::ComPtr;
using graphics::Device;

struct MorphPipeline {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> state, bounds, transform;
    MorphPipeline(Device& device, std::filesystem::path const& shaders) {
        using graphics::check;
        D3D12_ROOT_PARAMETER p[5]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[2].Constants.Num32BitValues = 4;
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[3].Descriptor.ShaderRegister = 1;
        p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[4].Constants.ShaderRegister = 1;
        p[4].Constants.Num32BitValues = 17;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 5;
        desc.pParameters = p;
        ComPtr<ID3DBlob> bytes, errors;
        check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, &errors), "Serialize morph signature");
        check(device.native().CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&root)),
              "Create morph signature");
        auto create = [&](char const* filename, ComPtr<ID3D12PipelineState>& pso) {
            auto                              shader = graphics::load_shader(shaders / filename);
            D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
            pipeline.pRootSignature = root.Get();
            pipeline.CS = {shader.data(), shader.size()};
            check(device.native().CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pso)), "Create morph pipeline");
        };
        create("MorphPositions.dxil", state);
        create("MorphBounds.dxil", bounds);
        create("TransformMorphBounds.dxil", transform);
    }
};

struct MorphStreams {
    struct Slot {
        ComPtr<ID3D12Resource>    output;
        std::weak_ptr<RenderMesh> owner;
        // A failed parameter upload can leave an allocated slot in COMMON.
        bool initialized = false;
    };
    std::shared_ptr<assets::MeshAsset const> bind;
    ComPtr<ID3D12Resource>                   input, indices;
    std::shared_ptr<MorphPipeline>           pipeline;
    std::vector<Slot>                        slots;
};

std::shared_ptr<RenderMesh> RenderResources::morph_mesh(std::shared_ptr<assets::MeshAsset const> const& source,
                                                        std::filesystem::path const&                    shaders) {
    auto const& recipe = source->morph_pose;
    if (!recipe || recipe->evaluated.lock() != source || source->vertices.empty() || source->vertices.size() > 65535U * 64U)
        return {};
    auto const& bind = *recipe->bind;
    auto        previous = recipe;
    static_assert(sizeof(assets::MeshSkinVertex) == 8 && sizeof(assets::MeshSkinInfluence) == 8);
    // Raw byte addresses are 32-bit. Keep the two pose records inside
    // the reusable upload arena and the dispatch inside D3D12's X limit.
    auto const input_bytes = bind.vertices.size() * (sizeof(assets::MeshVertex) + sizeof(DirectX::XMFLOAT3) * recipe->weights.size()) +
                             bind.skin_vertices.size() * sizeof(assets::MeshSkinVertex) +
                             bind.skin_influences.size() * sizeof(assets::MeshSkinInfluence);
    auto const pose_bytes = recipe->weights.size() * sizeof(float) + recipe->palette.size() * sizeof(DirectX::XMFLOAT4X4);
    if (input_bytes > UINT_MAX || pose_bytes == 0 || pose_bytes > 8U * 1024U * 1024U)
        return {};
    if (source->previous_pose_valid) {
        auto const prior = source->previous_pose_source.lock();
        if (!prior || !prior->morph_pose || prior->morph_pose->evaluated.lock() != prior || prior->morph_pose->bind != recipe->bind)
            return {};
        previous = prior->morph_pose;
        if (previous->palette.size() != recipe->palette.size())
            return {};
    }
    auto& pipeline = morph_pipelines_[shaders];
    if (!pipeline)
        pipeline = std::make_shared<MorphPipeline>(device_, shaders);
    auto&      weak = morph_streams_[&bind];
    auto       bank = weak.lock();
    auto const count = static_cast<unsigned>(source->vertices.size());
    auto const vertex_bytes = static_cast<unsigned>(sizeof(assets::MeshVertex) * count);
    auto const motion_bytes = static_cast<unsigned>(sizeof(DirectX::XMFLOAT3) * count);
    if (!bank) {
        std::vector<std::span<std::byte const>> tails;
        for (auto const& target : bind.morph_targets)
            tails.push_back(std::as_bytes(std::span(target.positions)));
        if (!recipe->palette.empty()) {
            tails.push_back(std::as_bytes(std::span(bind.skin_vertices)));
            tails.push_back(std::as_bytes(std::span(bind.skin_influences)));
        }
        graphics::StaticBufferUpload inputs[] = {
            {.bytes = std::as_bytes(std::span(bind.vertices)),
             .final_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
             .name = L"Morph bind and deltas",
             .subsystem = graphics::MemorySubsystem::Geometry,
             .additional = tails},
            {.bytes = std::as_bytes(std::span(bind.indices)),
             .final_state = D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
             .name = L"Morph topology",
             .subsystem = graphics::MemorySubsystem::Geometry}};
        auto resident = graphics::upload_fresh_buffers(device_, inputs);
        bank = std::make_shared<MorphStreams>();
        bank->bind = recipe->bind;
        bank->pipeline = pipeline;
        bank->input = resident[0];
        bank->indices = resident[1];
        weak = bank;
    }
    // A view retaining a pose owns its slot. All uses and subsequent
    // writes are ordered on the direct queue, including visibility copies.
    // Keep at most one spare after other views drop their poses. Never
    // retain a peak number of outputs for the bind mesh's whole lifetime.
    bool spare = false;
    for (auto slot = bank->slots.begin(); slot != bank->slots.end();) {
        if (!slot->owner.expired()) {
            ++slot;
            continue;
        }
        if (!spare) {
            spare = true;
            ++slot;
            continue;
        }
        ID3D12Resource* retired[]{slot->output.Get()};
        device_.defer_release(retired);
        slot = bank->slots.erase(slot);
    }
    auto           it = std::ranges::find_if(bank->slots, [](auto const& slot) { return slot.owner.expired(); });
    bool const     fresh = it == bank->slots.end();
    unsigned const groups = (count + 63U) / 64U;
    // One group writes the result directly. Larger poses reserve disjoint
    // scratch after the result, reused with the same output slot.
    auto const bounds_bytes = 2U * sizeof(DirectX::XMFLOAT3) * (groups == 1U ? 1U : groups + 1U);
    if (fresh) {
        auto output = graphics::create_buffer(device_.native(), vertex_bytes + motion_bytes + bounds_bytes, D3D12_HEAP_TYPE_DEFAULT,
                                              D3D12_RESOURCE_STATE_COMMON, L"Morph vertices and history",
                                              graphics::MemorySubsystem::Geometry, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        bank->slots.push_back({output, {}});
        it = bank->slots.end() - 1;
    }
    auto const&    output = it->output;
    constexpr auto state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    struct Constants {
        unsigned count, targets, skinned, pose_stride;
    } params{count, static_cast<unsigned>(recipe->weights.size()), !recipe->palette.empty(), static_cast<unsigned>(pose_bytes)};
    auto                  inputs = device_.stage_upload(pose_bytes * 2);
    void*                 mapped = nullptr;
    constexpr D3D12_RANGE no_read{};
    graphics::check(inputs->Map(0, &no_read, &mapped), "Map deformation parameters");
    auto cursor = static_cast<std::byte*>(mapped);
    auto append = [&](auto const& values) {
        auto const bytes = std::as_bytes(std::span(values));
        if (!bytes.empty())
            std::memcpy(cursor, bytes.data(), bytes.size());
        cursor += bytes.size();
    };
    append(recipe->weights);
    append(recipe->palette);
    append(previous->weights);
    append(previous->palette);
    D3D12_RANGE const written{0U, pose_bytes * 2};
    inputs->Unmap(0, &written);
    auto& list = device_.begin();
    try {
        // The queue retains one owner per submission. Keep the exact
        // resources bound here alive independently of slot pruning.
        struct Submission {
            std::shared_ptr<MorphPipeline> pipeline;
            ComPtr<ID3D12Resource>         input, output;
        };
        device_.retain_recording_owner(std::make_shared<Submission>(Submission{pipeline, bank->input, output}));
        Device::transition(list, *output.Get(), it->initialized ? state : D3D12_RESOURCE_STATE_COMMON, write);
        list.SetComputeRootSignature(pipeline->root.Get());
        list.SetPipelineState(pipeline->state.Get());
        list.SetComputeRootShaderResourceView(0, bank->input->GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
        list.SetComputeRoot32BitConstants(2, 4, &params, 0);
        list.SetComputeRootShaderResourceView(3, inputs->GetGPUVirtualAddress());
        list.Dispatch(groups, 1, 1);
        if (groups > 1) {
            Device::order_uav(list, output.Get(), D3D12_BARRIER_SYNC_COMPUTE_SHADING);
            list.SetPipelineState(pipeline->bounds.Get());
            list.Dispatch(1, 1, 1);
        }
        Device::transition(list, *output.Get(), write, state);
        device_.submit(false);
        it->initialized = true;
    } catch (...) {
        device_.cancel_recording();
        if (fresh)
            bank->slots.pop_back();
        throw;
    }
    auto mesh = remember_mesh(source, output, bank->indices, output);
    mesh->vertex_view.SizeInBytes = vertex_bytes;
    mesh->previous_vertex_view.BufferLocation += vertex_bytes;
    mesh->previous_vertex_view.SizeInBytes = motion_bytes;
    mesh->morph_streams = bank;
    it->owner = mesh;
    return mesh;
}

void RenderResources::record_morph_bounds(ID3D12GraphicsCommandList& list, RenderMesh const& mesh, DirectX::XMFLOAT4X4 const& transform,
                                          ID3D12Resource& destination, unsigned row) {
    static_assert(sizeof(CullingBounds) == 32 && offsetof(CullingBounds, max) == 12 && offsetof(CullingBounds, casts_shadows) == 24);
    auto const address = mesh.morph_bounds_address();
    if (!address || row >= UINT_MAX / sizeof(CullingBounds) || row >= destination.GetDesc().Width / sizeof(CullingBounds))
        throw std::invalid_argument("Invalid GPU pose bounds row.");
    auto const&    pipeline = *mesh.morph_streams->pipeline;
    constexpr auto state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Device::transition(list, *mesh.vertices.Get(), state, read);
    list.SetComputeRootSignature(pipeline.root.Get());
    list.SetPipelineState(pipeline.transform.Get());
    list.SetComputeRootShaderResourceView(0, address);
    list.SetComputeRootUnorderedAccessView(1, destination.GetGPUVirtualAddress());
    list.SetComputeRoot32BitConstants(4, 16, &transform, 0);
    list.SetComputeRoot32BitConstant(4, row, 16);
    list.Dispatch(1, 1, 1);
    Device::transition(list, *mesh.vertices.Get(), read, state);
}
} // namespace tajs::renderer
