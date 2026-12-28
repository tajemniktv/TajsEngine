#include "engine/renderer/visibility/frustum_culling.h"

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/visibility/depth_pyramid.h"

#include "engine/graphics/memory/static_upload.h"

#include <algorithm>
#include <format>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace tajs::renderer {
namespace {
using graphics::check;
using graphics::Device;
using DirectX::XMFLOAT4X4;
using Microsoft::WRL::ComPtr;

constexpr auto argument_stride = graphics::d3d_uint<sizeof(D3D12_DRAW_INDEXED_ARGUMENTS)>();
constexpr auto compute_output_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto indirect_state = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;

struct CullConstants {
    std::array<DirectX::XMFLOAT4, 6> volume;
    unsigned                         regular_blocks;
    unsigned                         frustum;
    unsigned                         occlusion;
    unsigned                         mip_count;
    XMFLOAT4X4                       view_projection;
    std::array<unsigned, 2U>         viewport;
    unsigned                         predicate_offset;
    unsigned                         recovery;
    unsigned                         block_count;
    unsigned                         view_bytes;
    unsigned                         shadow_views;
    unsigned                         identity_draws;
    unsigned                         sparse;
};

constexpr unsigned constant_count = sizeof(CullConstants) / sizeof(unsigned);
static_assert(constant_count == 53U);
static_assert(constant_count + 5U * 2U + 1U <= 64U);

// Keep the aligned predicate outside the packed indirect commands and
// diagnostic copies. Every camera allocation can alternate prediction modes.
constexpr std::uint64_t predicate_offset(IndirectDrawLayout const& layout) {
    return (std::uint64_t{layout.camera_bytes} + 7U) & ~std::uint64_t{7};
}

std::uint64_t camera_storage(IndirectDrawLayout const& layout) {
    if (!layout.camera_bytes)
        return 0;
    auto const masks = layout.regular_blocks + layout.row_count() / 64U;
    auto const bytes = predicate_offset(layout) + 8U * (1U + masks);
    // Keep the unpredicated replay path for layouts at the shader address limit.
    return bytes <= UINT_MAX ? bytes : layout.camera_bytes;
}

bool can_predicate(IndirectDrawLayout const& layout) { return camera_storage(layout) > layout.camera_bytes; }

ComPtr<ID3D12Resource> allocate_arguments(Device& device, std::uint64_t bytes, wchar_t const* name) {
    return graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, name,
                                   graphics::MemorySubsystem::Visibility, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
}

bool valid_bounds(CullingBounds const& box) {
    return std::isfinite(box.min.x) && std::isfinite(box.min.y) && std::isfinite(box.min.z) && std::isfinite(box.max.x) &&
           std::isfinite(box.max.y) && std::isfinite(box.max.z) && box.min.x <= box.max.x && box.min.y <= box.max.y &&
           box.min.z <= box.max.z;
}
} // namespace

FrustumCulling::FrustumCulling(Device& device, std::filesystem::path const& assets)
    : device_(device), assets_(assets), null_depth_(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1U,
                                                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, L"Culling fallback depth") {
    constexpr D3D12_DESCRIPTOR_RANGE      depth_range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                                      .NumDescriptors = 1U,
                                                      .BaseShaderRegister = 3U,
                                                      .RegisterSpace = 0U,
                                                      .OffsetInDescriptorsFromTableStart = 0U};
    D3D12_SHADER_RESOURCE_VIEW_DESC const depth_view{
        .Format = DXGI_FORMAT_R32_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.native().CreateShaderResourceView(nullptr, &depth_view, null_depth_.cpu(0U));
    D3D12_ROOT_PARAMETER const parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
         .Constants = {.ShaderRegister = 0U, .RegisterSpace = 0U, .Num32BitValues = constant_count},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV,
         .Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 0U},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV,
         .Descriptor = {.ShaderRegister = 1U, .RegisterSpace = 0U},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV,
         .Descriptor = {.ShaderRegister = 2U, .RegisterSpace = 0U},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV,
         .Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 0U},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV,
         .Descriptor = {.ShaderRegister = 4U, .RegisterSpace = 0U},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
         .DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &depth_range},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
    };
    D3D12_ROOT_SIGNATURE_DESC const root_desc{.NumParameters = static_cast<unsigned>(std::size(parameters)),
                                              .pParameters = parameters,
                                              .NumStaticSamplers = 0U,
                                              .pStaticSamplers = nullptr,
                                              .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob>                serialized;
    ComPtr<ID3DBlob>                errors;
    auto const                      serialize = D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors);
    if (FAILED(serialize) && errors != nullptr) {
        throw std::runtime_error("The frustum culling root signature is invalid: " +
                                 std::string(static_cast<char const*>(errors->GetBufferPointer()), errors->GetBufferSize()));
    }
    check(serialize, "Serialize frustum culling root signature");
    auto& native = device_.native();
    check(native.CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
          "Create frustum culling root signature");
    D3D12_INDIRECT_ARGUMENT_DESC command{};
    command.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC const signature{
        .ByteStride = argument_stride, .NumArgumentDescs = 1U, .pArgumentDescs = &command, .NodeMask = 0U};
    check(native.CreateCommandSignature(&signature, nullptr, IID_PPV_ARGS(&signature_)), "Create indexed indirect draw signature");
}

PipelinePreparation FrustumCulling::poll_pipeline(RenderResources& resources, FramePlan const& plan, bool wait, bool feedback) {
    bool const wave = plan.effective.wave_culling;
    auto&      variant = wave ? wave_ : scalar_;
    auto&      unused = wave ? scalar_ : wave_;
    unused.job.cancel();
    if (!plan.pass(Stage::Culling).required && !plan.pass(Stage::OcclusionCulling).required && !plan.pass(Stage::ShadowCulling).required) {
        variant.job.cancel();
        requests_.job.cancel();
        return {};
    }

    auto* const worker = resources.pipeline_worker();
    auto&       cache = resources.compute_pipelines(assets_);
    auto        prepare = [&](Variant& target, char const* name, std::optional<NativePipeline>& shared) -> PipelinePreparation {
        if (target.pipeline)
            return {};
        return target.job.poll(
            worker, wait, name,
            [file = assets_ / name, root = root_, device = ComPtr<ID3D12Device>(&device_.native()),
             warm = worker && device_.diagnostics_status().gpu_validation](std::stop_token cancel) {
                NativePipeline result;
                auto const     shader = graphics::load_shader(file);
                if (!cancel.stop_requested()) {
                    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
                    pipeline.pRootSignature = root.Get();
                    pipeline.CS = {shader.data(), shader.size()};
                    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Pipeline.CreateCompute", diagnostics::Category::Pipeline);
                    check(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&result)), "Create frustum culling pipeline");
                    if (warm && !cancel.stop_requested())
                        graphics::warm_validation_pipeline(*device.Get(), *result.Get());
                }
                return result;
            },
            [&](NativePipeline result) { target.pipeline = std::move(result); }, worker ? &shared : nullptr);
    };
    auto result =
        prepare(variant, wave ? "CullInstances-wave.dxil" : "CullInstances.dxil", wave ? cache.wave_culling : cache.scalar_culling);
    if (!feedback) {
        requests_.job.cancel();
        return result;
    }
    if (result.state != PipelinePreparation::State::Ready)
        return result;
    return prepare(requests_, "RequestMeshPages.dxil", cache.page_requests);
}

void FrustumCulling::update_thresholds(std::span<ThresholdUpdate const> updates) {
    if (updates.empty())
        return;
    // The old command table may still be read by a queued frame. Complete
    // the replacement before changing either the GPU or CPU view of it.
    auto next = layout_.commands;
    for (auto const& update : updates)
        next.at(update.command).refine_below_w = update.refine_below_w;
    if (next == layout_.commands)
        return;
    replace_commands(next, blocked_parents_);
    layout_.commands = std::move(next);
}

void FrustumCulling::update_missing_groups(std::span<unsigned const> unavailable, DetailAdmission admission) {
    std::vector<unsigned> blocked;
    blocked.reserve(unavailable.size());
    for (unsigned child : unavailable) {
        auto const parent = layout_.commands.at(child).parent;
        if (parent == ~0U)
            throw std::invalid_argument("Cannot withdraw a pinned hierarchy root.");
        blocked.push_back(parent);
    }
    std::ranges::sort(blocked);
    blocked.erase(std::ranges::unique(blocked).begin(), blocked.end());
    admission.incomplete_parents = static_cast<unsigned>(blocked.size());
    if (blocked == blocked_parents_) {
        admission_ = admission;
        return;
    }
    if (blocked_parents_.empty()) {
        // Sparse GPU traversal follows every ancestor. Validate the forest
        // once before enabling that path, including cross-page back edges.
        std::vector<unsigned char> state(layout_.commands.size());
        for (unsigned start = 0; start < state.size(); ++start) {
            auto node = start;
            while (node != ~0U && !state[node]) {
                state[node] = 1;
                node = layout_.commands[node].parent;
            }
            if (node != ~0U && state[node] == 1)
                throw std::invalid_argument("Cyclic hierarchy cannot recover missing groups.");
            for (node = start; node != ~0U && state[node] == 1; node = layout_.commands[node].parent)
                state[node] = 2;
        }
    }
    replace_commands(layout_.commands, blocked);
    admission_ = admission;
    blocked_parents_ = std::move(blocked);
    invalidate_decisions();
}

void FrustumCulling::replace_commands(std::span<CullingCommand const> commands, std::span<unsigned const> blocked) {
    // Retain original thresholds for readmission and lens changes. A negative
    // GPU threshold marks an incomplete replacement set in the camera view. Shadow views consume the original magnitude.
    std::vector<CullingCommand> encoded;
    if (!blocked.empty()) {
        encoded.assign(commands.begin(), commands.end());
        for (auto parent : blocked)
            encoded[parent].refine_below_w = -encoded[parent].refine_below_w;
        commands = encoded;
    }
    auto            replacement = device_.upload(std::as_bytes(commands));
    ID3D12Resource* old[]{commands_.Get()};
    device_.defer_release(old);
    commands_ = std::move(replacement);
}

FrustumCulling::Publication FrustumCulling::prepare(std::span<CullingBounds const> bounds, std::span<CullingBatch> batches,
                                                    std::vector<CullingCommand> commands, std::size_t source_count,
                                                    ID3D12Resource* generated_bounds, bool persistent, bool writable_bounds) {
    if (auto it = std::ranges::find_if_not(bounds, valid_bounds); it != bounds.end())
        throw std::invalid_argument(std::format(
            "Culling bounds must be finite and ordered. Row {} / {}, generated {}, min {} {} {}, max {} {} {}", it - bounds.begin(),
            bounds.size(), generated_bounds != nullptr, it->min.x, it->min.y, it->min.z, it->max.x, it->max.y, it->max.z));

    Publication next;
    next.layout = IndirectDrawLayout::prepare(batches, std::move(commands), bounds.size(), source_count);
    next.resized = camera_storage(next.layout) != camera_storage(layout_);
    if (next.layout.view_bytes) {
        if (generated_bounds) {
            auto const desc = generated_bounds->GetDesc();
            if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || desc.Width != bounds.size_bytes())
                throw std::invalid_argument("Generated culling bounds must cover the exact command rows.");
            next.bounds = generated_bounds;
        } else {
            std::vector<CullingBounds> grouped;
            if (std::ranges::any_of(next.layout.blocks, [](auto const& block) { return block.row_count >= 128; })) {
                // Two children per 64 placements, plus one partial chunk
                // per eligible block (at least 256 original rows each).
                grouped.reserve(bounds.size() + next.layout.regular_blocks + 2 * (bounds.size() / 64 + bounds.size() / 256));
                grouped.assign(bounds.begin(), bounds.end());
                next.layout.append_parents(grouped);
                bounds = grouped;
            }
            next.persistent = persistent;
            if (persistent || writable_bounds) {
                Buffer destination;
                if (writable_bounds)
                    destination = allocate_arguments(device_, bounds.size_bytes(), L"Deformed culling bounds");
                graphics::StaticBufferUpload upload{.bytes = std::as_bytes(bounds),
                                                    .final_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                    .name = L"Animated culling bounds",
                                                    .subsystem = graphics::MemorySubsystem::Visibility,
                                                    .destination = destination.Get()};
                next.bounds = graphics::upload_static_buffers(device_, std::span(&upload, 1)).front();
            } else
                next.bounds = device_.upload(std::as_bytes(bounds));
        }
        next.blocks = next.layout.blocks == layout_.blocks ? blocks_ : device_.upload(std::as_bytes(std::span(next.layout.blocks)));
        next.commands = blocked_parents_.empty() && next.layout.commands == layout_.commands
                            ? commands_
                            : device_.upload(std::as_bytes(std::span(next.layout.commands)));
        next.draw_arguments =
            next.resized ? allocate_arguments(device_, camera_storage(next.layout), L"Camera indirect ranges") : draw_arguments_;
    }
    return next;
}

std::array<ID3D12Resource*, 4U> FrustumCulling::retired_resources(Publication const& publication) const {
    auto replaced = [](Buffer const& current, Buffer const& next) { return current.Get() == next.Get() ? nullptr : current.Get(); };
    return {replaced(bounds_, publication.bounds), replaced(blocks_, publication.blocks), replaced(commands_, publication.commands),
            replaced(draw_arguments_, publication.draw_arguments)};
}

std::optional<FrustumCulling::BoundsPatch>
FrustumCulling::prepare_patch(std::span<CullingBatch const> batches, std::span<unsigned const> dirty,
                              std::function<CullingBounds(unsigned, unsigned)> const& read) const {
    if (!persistent_ || dirty.empty())
        return std::nullopt;
    BoundsPatch patch{bounds_.Get(), {}, {}};
    struct Affected {
        unsigned block, batch;
    };
    std::vector<Affected> affected;
    while (!dirty.empty()) {
        unsigned const row = dirty.front();
        auto           end = std::ranges::upper_bound(batches, row, {}, &CullingBatch::first);
        if (end == batches.begin())
            return std::nullopt;
        auto const&    batch = *std::prev(end);
        unsigned const offset = row - batch.first;
        if (offset >= batch.count)
            return std::nullopt;
        unsigned count = 1;
        while (count < dirty.size() && count < batch.count - offset && dirty[count] == row + count)
            ++count;
        dirty = dirty.subspan(count);
        // Upload each contiguous placement run in command-major order.
        // Dispatch blocks cover instance-major rows and can split a placement.
        for (unsigned j = 0; j < batch.command_count; ++j) {
            auto const leaf = layout_.commands.at(batch.first_command + j).first + offset;
            if (!patch.ranges.empty() && patch.ranges.back().first + patch.ranges.back().count == leaf)
                patch.ranges.back().count += count;
            else
                patch.ranges.push_back({leaf, count});
            for (unsigned n = 0; n < count; ++n) {
                auto const box = read(row + n, batch.cluster_bounds ? j : ~0U);
                if (!valid_bounds(box))
                    throw std::invalid_argument("Animated culling bounds must be finite and ordered.");
                patch.data.push_back(box);
            }
        }
        unsigned const first = offset * batch.command_count;
        auto const&    head = layout_.blocks.at(batch.first_block);
        auto const     index = batch.first_block + first / head.row_count;
        for (unsigned i = index;; ++i) {
            auto const& block = layout_.blocks.at(i);
            if (block.parent_bounds != ~0U && (affected.empty() || affected.back().block != i))
                affected.push_back({i, static_cast<unsigned>(&batch - batches.data())});
            if (block.first_row + block.row_count >= first + count * batch.command_count)
                break;
        }
    }
    for (auto [index, batch_index] : affected) {
        auto const& block = layout_.blocks[index];
        auto const  start = patch.data.size();
        layout_.rebuild_parent(index, patch.data, [&](unsigned command, unsigned offset) {
            // A packed singleton block spans consecutive one-command batches.
            auto const& reference = batches[batch_index];
            auto const& owner = block.command_count ? reference : batches[batch_index + command - reference.first_command];
            return read(layout_.commands[command].source_first + offset, owner.cluster_bounds ? command - owner.first_command : ~0U);
        });
        patch.ranges.push_back({block.parent_bounds, patch.data.size() - start});
    }
    return patch;
}

void FrustumCulling::publish(Publication publication) {
    admission_ = {};
    blocked_parents_.clear();
    persistent_ = publication.persistent;
    bounds_ = std::move(publication.bounds);
    commands_ = std::move(publication.commands);
    blocks_ = std::move(publication.blocks);
    draw_arguments_ = std::move(publication.draw_arguments);
    layout_ = std::move(publication.layout);
    prediction_.reset();
    shadow_count_ = 0;
    if (publication.resized) {
        recorded_ = false;
        recorded_identity_.Reset();
    }
}

void FrustumCulling::record(ID3D12GraphicsCommandList& list, XMFLOAT4X4 const& view_projection, FrameOptions const& options,
                            DepthPyramid const* depth, ID3D12CommandSignature* identity, XMFLOAT4X4 const* depth_projection) {
    recorded_identity_ = layout_.has_clusters() ? identity : nullptr;
    if (depth_projection || options.depth_prediction != DepthPrediction::Measure) {
        prediction_.reset();
    }
    if (layout_.blocks.empty()) {
        return;
    }
    dispatch(list, view_projection, options, depth, nullptr, depth_projection);
    if (depth_projection && options.depth_prediction == DepthPrediction::Measure) {
        // Diagnostic copies are excluded from baseline timings. Save exact
        // draw ranges before recovery overwrites the same indirect buffer.
        auto const bytes = recorded_identity_ ? layout_.camera_bytes : layout_.view_bytes;
        prediction_ =
            std::make_shared<Buffer>(graphics::create_buffer(device_.native(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                                             L"Predicted depth arguments", graphics::MemorySubsystem::Diagnostics));
        device_.retain_recording_owner(prediction_);
        Device::transition(list, *prediction_->Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        Device::transition(list, *draw_arguments_.Get(), indirect_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list.CopyBufferRegion(prediction_->Get(), 0U, draw_arguments_.Get(), 0U, bytes);
        Device::transition(list, *draw_arguments_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, indirect_state);
        Device::transition(list, *prediction_->Get(), D3D12_RESOURCE_STATE_COPY_DEST, indirect_state);
    }
}

unsigned FrustumCulling::prepare_shadows(unsigned requested) {
    auto const count = std::min(requested, layout_.shadow_capacity());
    if (!count) {
        return 0;
    }
    unsigned const available = shadow_arguments_ ? static_cast<unsigned>(shadow_arguments_->GetDesc().Width / layout_.view_bytes) : 0;
    if (available >= count) {
        return count;
    }
    auto const describe = [&](unsigned views) {
        return graphics::buffer_description(layout_.view_bytes * views, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    };
    auto const smaller = describe(std::max(1U, count / 2));
    auto       next = graphics::create_optional_resource(device_, describe(count), D3D12_RESOURCE_STATE_COMMON, L"Shadow indirect ranges",
                                                         graphics::MemorySubsystem::Visibility, count / 2 > available ? &smaller : nullptr);
    if (!next) {
        return available;
    }
    if (shadow_arguments_) {
        device_.defer_release(std::array{shadow_arguments_.Get()});
    }
    shadow_arguments_ = std::move(next);
    shadow_recorded_ = false;
    return static_cast<unsigned>(shadow_arguments_->GetDesc().Width / layout_.view_bytes);
}

void FrustumCulling::record_shadows(ID3D12GraphicsCommandList& list, std::span<CullingVolume const> views, FrameOptions const& options) {
    shadow_count_ = static_cast<unsigned>(views.size());
    if (!shadow_count_) {
        return;
    }

    auto const volumes = device_.upload(std::as_bytes(views.first(shadow_count_)));
    device_.retain_upload_targets(std::array{volumes.Get()});
    dispatch(list, {}, options, nullptr, volumes.Get());
}

void FrustumCulling::dispatch(ID3D12GraphicsCommandList& list, XMFLOAT4X4 const& view_projection, FrameOptions const& options,
                              DepthPyramid const* depth, ID3D12Resource* volumes, XMFLOAT4X4 const* depth_projection) {
    bool const shadows = volumes != nullptr;
    auto&      output = shadows ? shadow_arguments_ : draw_arguments_;
    auto&      recorded = shadows ? shadow_recorded_ : recorded_;
    Device::transition(list, *output.Get(), recorded ? indirect_state : D3D12_RESOURCE_STATE_COMMON, compute_output_state);

    CullConstants const frame{.volume = culling_volume(view_projection).planes,
                              .regular_blocks = layout_.regular_blocks,
                              .frustum = shadows || options.gpu_frustum_culling ? 1U : 0U,
                              .occlusion = depth ? 1U : 0U,
                              .mip_count = depth ? depth->mip_count() : 0U,
                              .view_projection = depth_projection ? *depth_projection : view_projection,
                              .viewport = {depth ? depth->width() : 0U, depth ? depth->height() : 0U},
                              .predicate_offset = !shadows && options.depth_prediction == DepthPrediction::Enabled && can_predicate(layout_)
                                                      ? static_cast<unsigned>(predicate_offset(layout_))
                                                      : 0U,
                              .recovery = depth_projection ? 0U : 1U,
                              .block_count = static_cast<unsigned>(layout_.blocks.size()),
                              .view_bytes = layout_.view_bytes,
                              .shadow_views = shadows ? shadow_count_ : 0U,
                              .identity_draws = !shadows && recorded_identity_ ? 1U : 0U,
                              .sparse = blocked_parents_.empty() ? 0U : 1U};
    ID3D12DescriptorHeap* heaps[]{depth ? depth->heap() : null_depth_.native()};
    list.SetDescriptorHeaps(1U, heaps);
    list.SetComputeRootSignature(root_.Get());
    list.SetPipelineState((options.wave_culling ? wave_ : scalar_).pipeline.Get());
    list.SetComputeRoot32BitConstants(0U, constant_count, &frame, 0U);
    list.SetComputeRootShaderResourceView(1U, blocks_->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(2U, bounds_->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(3U, commands_->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(4U, output->GetGPUVirtualAddress());
    // The camera uses inline planes and does not dereference the light SRV.
    list.SetComputeRootShaderResourceView(5U, shadows ? volumes->GetGPUVirtualAddress() : bounds_->GetGPUVirtualAddress());
    list.SetComputeRootDescriptorTable(6U, depth ? depth->view() : null_depth_.gpu(0U));
    constexpr auto limit = graphics::d3d_uint<D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION>();
    auto const     groups = layout_.dispatch_groups();
    {
        auto const scope = gpu_detail(list, [&] {
            return std::format("{} culling (views {})", options.wave_culling ? "Wave" : "Scalar", shadows ? shadow_count_ : 1U);
        });
        list.Dispatch(std::min(groups, limit), shadows ? shadow_count_ : 1U, (groups + limit - 1U) / limit);
    }
    Device::transition(list, *output.Get(), compute_output_state, indirect_state);
    recorded = true;
}

void FrustumCulling::record_feedback(ID3D12GraphicsCommandList& list, std::shared_ptr<PageFeedback> const& feedback,
                                     XMFLOAT4X4 const& projection, DirectX::XMFLOAT4 const& forward, float near_plane,
                                     bool perspective) const {
    auto& batch = *feedback;
    static_assert(sizeof(PageRange) == 24 && sizeof(PageCandidate) == 24 && sizeof(MeshPageRequest) == 16);
    if (batch.ranges.empty() || batch.pending || !requests_.pipeline)
        return;
    auto const remaining = PageFeedback::remaining_after_source(PageFeedback::bytes, batch.ranges.size(), 0);
    if (!remaining || batch.candidates.size() > *remaining / sizeof(PageCandidate)) {
        batch.unavailable = true;
        return;
    }
    auto const count = static_cast<unsigned>(batch.ranges.size());
    auto const bytes = count * sizeof(MeshPageRequest);
    if (!batch.readback) {
        try {
            batch.requests.reserve(count);
            batch.missing.reserve(count);
            auto const             candidates = std::as_bytes(std::span(batch.candidates));
            auto const             ranges = std::as_bytes(std::span(batch.ranges));
            std::vector<std::byte> table;
            table.reserve(candidates.size() + ranges.size());
            table.insert(table.end(), candidates.begin(), candidates.end());
            table.insert(table.end(), ranges.begin(), ranges.end());
            auto input = device_.upload(table);
            auto output = graphics::create_buffer(device_.native(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                                  L"Geometry page requests", graphics::MemorySubsystem::Visibility,
                                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            batch.readback = graphics::create_buffer(device_.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                                     L"Geometry request readback", graphics::MemorySubsystem::Visibility);
            batch.metadata = std::move(input);
            batch.output = std::move(output);
        } catch (graphics::GpuResourceOutOfMemory const&) {
            batch.unavailable = true;
            return;
        }
    }

    // The completion owns this exact table and its buffers. Replacing the
    // selection drops the consumer, even if ordinals repeat in the new one.
    device_.observe_recording([feedback, bytes](auto const& submission) {
        auto& result = *feedback;
        result.pending = false;
        result.ready = false;
        if (!submission.complete() || submission.error != graphics::SubmissionError::None) {
            result.pose.reset();
            return;
        }
        D3D12_RANGE const range{0, bytes}, empty{};
        void*             data = nullptr;
        if (FAILED(result.readback->Map(0, &range, &data))) {
            result.unavailable = true;
            return;
        }
        auto const* records = static_cast<MeshPageRequest const*>(data);
        result.requests.clear();
        result.missing.clear();
        for (std::size_t i = 0; i < result.ranges.size(); ++i) {
            auto const& page = result.ranges[i];
            auto const& request = records[i];
            if (request.source != page.source || request.group != page.group || request.level > 1 || !std::isfinite(request.priority) ||
                (request.level == 0 ? request.priority <= 0 : request.priority != 0)) {
                result.unavailable = true;
                break;
            }
            if (!request.level) {
                result.requests.push_back(request);
                if (!page.resident)
                    result.missing.push_back(request);
            }
        }
        result.readback->Unmap(0, &empty);
        result.ready = !result.unavailable;
    });
    batch.pending = true;
    batch.ready = false;
    auto const     scope = gpu_detail(list, "Geometry page requests");
    constexpr auto dispatch_limit = graphics::d3d_uint<D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION>();
    auto const     dispatch_rows = (count + dispatch_limit - 1U) / dispatch_limit;
    auto const     dispatch_columns = (count + dispatch_rows - 1U) / dispatch_rows;
    struct Constants {
        std::array<DirectX::XMFLOAT4, 6> planes;
        DirectX::XMFLOAT4                forward;
        float                            near_plane;
        unsigned                         perspective, count, dispatch_columns;
    } const frame{culling_volume(projection).planes, forward, near_plane, perspective ? 1U : 0U, count, dispatch_columns};
    static_assert(sizeof(Constants) == 32U * sizeof(unsigned));
    // The shared culling signature includes a depth table even though
    // request generation reads only bounds. Bind a valid table before
    // the frame descriptor heap is restored by the caller.
    ID3D12DescriptorHeap* heaps[]{null_depth_.native()};
    list.SetDescriptorHeaps(1U, heaps);
    list.SetComputeRootSignature(root_.Get());
    list.SetComputeRootDescriptorTable(6U, null_depth_.gpu(0U));
    list.SetPipelineState(requests_.pipeline.Get());
    list.SetComputeRoot32BitConstants(0, sizeof(Constants) / sizeof(unsigned), &frame, 0);
    list.SetComputeRootShaderResourceView(1, batch.metadata->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(2, batch.metadata->GetGPUVirtualAddress() + batch.candidates.size() * sizeof(PageCandidate));
    list.SetComputeRootUnorderedAccessView(4, batch.output->GetGPUVirtualAddress());
    Device::transition(list, *batch.output.Get(), D3D12_RESOURCE_STATE_COMMON, compute_output_state);
    list.Dispatch(dispatch_columns, dispatch_rows, 1);
    Device::transition(list, *batch.output.Get(), compute_output_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(batch.readback.Get(), 0, batch.output.Get(), 0, bytes);
    Device::transition(list, *batch.output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
}

SubmissionReadback FrustumCulling::copy_counts(ID3D12GraphicsCommandList& list, bool shadows) const {
    unsigned const views = shadows ? shadow_count_ : 1U;
    if (!views || layout_.blocks.empty())
        return {};
    auto const blocks = static_cast<unsigned>(layout_.blocks.size());
    auto const bytes = 2U * sizeof(unsigned) * blocks;
    auto       buffer = graphics::create_buffer(device_.native(), bytes * views, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                                L"Culling counters", graphics::MemorySubsystem::Diagnostics);
    auto&      source = *(shadows ? shadow_arguments_ : draw_arguments_).Get();
    auto const scope = gpu_detail(list, "Copy draw counts");
    Device::transition(list, source, indirect_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (unsigned view = 0; view < views; ++view)
        list.CopyBufferRegion(buffer.Get(), view * bytes, &source, view * layout_.view_bytes, bytes);
    Device::transition(list, source, D3D12_RESOURCE_STATE_COPY_SOURCE, indirect_state);
    return {std::move(buffer), blocks, views};
}

void SubmissionReadback::collect(GeometrySubmissions& result) const {
    if (!buffer)
        return;
    void*             data = nullptr;
    D3D12_RANGE const range{0, 2U * sizeof(unsigned) * blocks * views};
    if (FAILED(buffer->Map(0, &range, &data)))
        return;
    auto const* counts = static_cast<unsigned const*>(data);
    for (unsigned view = 0; view < views; ++view) {
        for (unsigned i = 0; i < blocks; ++i) {
            result.gpu_commands += counts[i];
            result.rejected += counts[blocks + i];
        }
        counts += 2U * blocks;
    }
    D3D12_RANGE const no_writes{};
    buffer->Unmap(0, &no_writes);
    result.gpu_counts_valid = true;
}

void FrustumCulling::predicate_recovery(ID3D12GraphicsCommandList& list) const {
    if (recorded_ && draw_arguments_ && !layout_.blocks.empty() && can_predicate(layout_))
        list.SetPredication(draw_arguments_.Get(), predicate_offset(layout_), D3D12_PREDICATION_OP_EQUAL_ZERO);
}

void FrustumCulling::draw(ID3D12GraphicsCommandList& list, CullingBatch const& batch, GeometrySubmissions& submissions, bool shadow,
                          unsigned view) const {
    if ((shadow ? view >= shadow_count_ : !recorded_ || view != 0U) || !batch.block_count || batch.first_block >= layout_.blocks.size() ||
        batch.block_count > layout_.blocks.size() - batch.first_block)
        throw std::out_of_range("There is no recorded indirect draw for this culling batch.");
    auto*      arguments = shadow ? shadow_arguments_.Get() : draw_arguments_.Get();
    bool const identity = !shadow && recorded_identity_;
    submissions.indirect += batch.block_count;
    submissions.candidates += std::uint64_t{batch.submission_span} * batch.count * batch.command_count;
    submissions.batches += batch.submission_span;
    auto const base = std::uint64_t{view} * layout_.view_bytes;
    for (unsigned i = batch.first_block; i < batch.first_block + batch.block_count; ++i) {
        // The visibility pass starts at base zero. ExecuteIndirect resets
        // the modified root constant to zero after each subrange call.
        bool const  primitive_base = identity && layout_.blocks[i].needs_primitive_base();
        auto* const signature = primitive_base ? recorded_identity_.Get() : signature_.Get();
        submissions.primitive_base_calls += primitive_base;
        list.ExecuteIndirect(signature, layout_.blocks[i].row_count, arguments, base + layout_.argument_offset(i, identity), arguments,
                             base + layout_.count_offset(i));
    }
}

std::vector<std::vector<unsigned>> FrustumCulling::read_counts(ID3D12Resource& buffer, unsigned views, bool identity,
                                                               std::span<std::uint8_t> visible) {
    auto const stride = identity ? layout_.camera_bytes : layout_.view_bytes;
    auto const bytes = std::uint64_t{views} * stride;
    auto       readback = graphics::create_buffer(device_.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                                  L"Indirect range diagnostics", graphics::MemorySubsystem::Diagnostics);
    auto&      list = device_.begin();
    Device::transition(list, buffer, indirect_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0U, &buffer, 0U, bytes);
    Device::transition(list, buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, indirect_state);
    device_.submit(true);
    D3D12_RANGE const range{.Begin = 0U, .End = static_cast<SIZE_T>(bytes)};
    void*             mapped = nullptr;
    check(readback->Map(0U, &range, &mapped), "Map indirect ranges");
    struct Unmap {
        ID3D12Resource& resource;
        ~Unmap() {
            constexpr D3D12_RANGE no_write{0U, 0U};
            resource.Unmap(0U, &no_write);
        }
    } unmap{*readback.Get()};
    auto const                         data = std::span(static_cast<std::byte const*>(mapped), static_cast<std::size_t>(bytes));
    std::vector<std::vector<unsigned>> result;
    result.reserve(views);
    for (unsigned view = 0; view < views; ++view)
        result.push_back(layout_.counts(data.subspan(view * stride, stride), identity, visible));
    return result;
}

std::vector<unsigned> FrustumCulling::capture_counts() {
    if (!recorded_ || !draw_arguments_)
        return {};
    auto result = read_counts(*draw_arguments_.Get(), 1, recorded_identity_ != nullptr);
    return std::move(result.front());
}

CullingDecisions FrustumCulling::capture_decisions() {
    if (!recorded_ || !draw_arguments_ || layout_.blocks.empty())
        throw std::logic_error("No camera draw arguments for this publication.");
    CullingDecisions result;
    result.detail = admission_;
    result.prediction_measured = prediction_ != nullptr;
    auto const                size = layout_.row_count();
    std::vector<std::uint8_t> first(size), final(size);
    bool const                identity = recorded_identity_ != nullptr;
    if (prediction_)
        static_cast<void>(read_counts(*prediction_->Get(), 1, identity, first));
    static_cast<void>(read_counts(*draw_arguments_.Get(), 1, identity, final));
    result.rows.reserve(size);
    for (auto const& command : layout_.commands) {
        for (unsigned instance = 0; instance < command.count; ++instance) {
            auto const i = command.first + instance;
            result.rows.push_back(
                {command.source_first + instance, command.first_index, command.index_count, final[i] != 0, first[i] != 0});
        }
    }
    return result;
}

DepthPredictionCounts CullingDecisions::counts() const {
    DepthPredictionCounts summary{.candidates = rows.size()};
    for (auto const& row : rows) {
        summary.final_visible += row.submitted;
        if (prediction_measured) {
            summary.predicted += row.predicted;
            summary.recovered += !row.predicted && row.submitted;
            summary.repeated += row.predicted && row.submitted;
        }
    }
    return summary;
}

CullingGrid CullingDecisions::grid(unsigned columns) const {
    if (!columns)
        throw std::invalid_argument("Culling grid requires a positive column count.");
    if (rows.empty())
        return {};
    unsigned const width = static_cast<unsigned>(std::min<std::size_t>(columns, rows.size()));
    auto const     height = 1 + (rows.size() - 1) / width;
    if (height > std::numeric_limits<unsigned>::max() || height > std::numeric_limits<std::size_t>::max() / width / 4)
        throw std::length_error("Culling grid dimensions exceed capture limits.");
    CullingGrid result{width, static_cast<unsigned>(height), std::vector<std::uint8_t>(height * width * 4)};
    using Pixel = std::array<std::uint8_t, 4>;
    constexpr Pixel omitted{64, 64, 64, 255}, submitted{0, 220, 80, 255}, predicted_only{255, 128, 0, 255}, recovered{48, 96, 255, 255},
        repeated{0, 225, 225, 255};
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto const& row = rows[i];
        auto const& pixel = !prediction_measured ? (row.submitted ? submitted : omitted)
                            : row.predicted      ? (row.submitted ? repeated : predicted_only)
                                                 : (row.submitted ? recovered : omitted);
        std::ranges::copy(pixel, result.rgba.data() + 4 * i);
    }
    return result;
}

DepthPredictionCounts FrustumCulling::capture_prediction() {
    if (!prediction_)
        throw std::logic_error("No predicted depth arguments for this publication.");
    return capture_decisions().counts();
}

std::vector<std::vector<unsigned>> FrustumCulling::capture_shadow_counts() {
    if (!shadow_count_)
        return {};
    return read_counts(*shadow_arguments_.Get(), shadow_count_, false);
}
} // namespace tajs::renderer
