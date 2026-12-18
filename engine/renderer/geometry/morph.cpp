#include "engine/renderer/geometry/render_resources.h"
#include <algorithm>
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/shaders/bytecode.h"

namespace tajs::renderer {
using Microsoft::WRL::ComPtr;
using graphics::Device;

struct MorphPipeline {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> state;
    MorphPipeline(Device& device, std::filesystem::path const& shaders) {
        using graphics::check;
        D3D12_ROOT_PARAMETER p[3]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[2].Constants.Num32BitValues = 3;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 3;
        desc.pParameters = p;
        ComPtr<ID3DBlob> bytes, errors;
        check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, &errors), "Serialize morph signature");
        check(device.native().CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&root)),
              "Create morph signature");
        auto                              shader = graphics::load_shader(shaders / "MorphPositions.dxil");
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = root.Get();
        pipeline.CS = {shader.data(), shader.size()};
        check(device.native().CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&state)), "Create morph pipeline");
    }
};

struct MorphStreams {
    struct Slot {
        ComPtr<ID3D12Resource>    output;
        std::weak_ptr<RenderMesh> owner;
    };
    std::shared_ptr<assets::MeshAsset const> bind;
    ComPtr<ID3D12Resource>                   input, indices;
    std::vector<Slot>                        slots;
};

std::shared_ptr<RenderMesh> RenderResources::morph_mesh(std::shared_ptr<assets::MeshAsset const> const& source,
                                                        std::filesystem::path const&                    shaders) {
    auto const& recipe = source->morph_pose;
    if (!recipe || recipe->evaluated.lock() != source || source->vertices.empty() || source->vertices.size() > 65535U * 64U)
        return {};
    auto const& bind = *recipe->bind;
    float       previous = recipe->weight;
    if (source->previous_pose_valid) {
        auto const prior = source->previous_pose_source.lock();
        if (!prior || !prior->morph_pose || prior->morph_pose->evaluated.lock() != prior || prior->morph_pose->bind != recipe->bind)
            return {};
        previous = prior->morph_pose->weight;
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
        // Position-only morphs preserve the CPU evaluator's normalized frame.
        auto base = source->vertices;
        for (unsigned i = 0; i < count; ++i)
            base[i].position = bind.vertices[i].position;
        std::array                   tails{std::as_bytes(std::span(bind.morph_targets.front().positions))};
        graphics::StaticBufferUpload inputs[] = {
            {.bytes = std::as_bytes(std::span(base)),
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
    auto       it = std::ranges::find_if(bank->slots, [](auto const& slot) { return slot.owner.expired(); });
    bool const fresh = it == bank->slots.end();
    if (fresh) {
        auto output = graphics::create_buffer(device_.native(), vertex_bytes + motion_bytes, D3D12_HEAP_TYPE_DEFAULT,
                                              D3D12_RESOURCE_STATE_COMMON, L"Morph vertices and history",
                                              graphics::MemorySubsystem::Geometry, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        bank->slots.push_back({output, {}});
        it = bank->slots.end() - 1;
    }
    auto const&    output = it->output;
    constexpr auto state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    struct Constants {
        unsigned count;
        float    current, previous;
    } params{count, recipe->weight, previous};
    auto& list = device_.begin();
    try {
        // The queue retains one owner per submission. Keep the exact
        // resources bound here alive independently of slot pruning.
        struct Submission {
            std::shared_ptr<MorphPipeline> pipeline;
            ComPtr<ID3D12Resource>         input, output;
        };
        device_.retain_recording_owner(std::make_shared<Submission>(Submission{pipeline, bank->input, output}));
        Device::transition(list, *output.Get(), fresh ? D3D12_RESOURCE_STATE_COMMON : state, write);
        list.SetComputeRootSignature(pipeline->root.Get());
        list.SetPipelineState(pipeline->state.Get());
        list.SetComputeRootShaderResourceView(0, bank->input->GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
        list.SetComputeRoot32BitConstants(2, 3, &params, 0);
        list.Dispatch((count + 63) / 64, 1, 1);
        Device::transition(list, *output.Get(), write, state);
        device_.submit(false);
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
} // namespace tajs::renderer
