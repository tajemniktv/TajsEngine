#include "engine/renderer/visibility/frustum_culling.h"

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/visibility/depth_pyramid.h"

#include <algorithm>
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
using DirectX::XMFLOAT4;
using DirectX::XMFLOAT4X4;
using Microsoft::WRL::ComPtr;

constexpr auto argument_stride = graphics::d3d_uint<sizeof(D3D12_DRAW_INDEXED_ARGUMENTS)>();
constexpr auto original_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr auto compute_input_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto compute_output_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto indirect_state = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;

static_assert(sizeof(CullingBounds) == 24U);
static_assert(sizeof(CullingCommand) == 20U);
static_assert(offsetof(CullingCommand, source_first) == 12U);
static_assert(offsetof(CullingCommand, first_index) == 16U);
static_assert(argument_stride == 20U);

struct CullConstants {
    std::array<XMFLOAT4, 6U> planes;
    unsigned                 stride;
    unsigned                 frustum;
    unsigned                 occlusion;
    unsigned                 mip_count;
    XMFLOAT4X4               view_projection;
    std::array<unsigned, 2U> viewport;
    std::array<unsigned, 2U> pyramid;
};

constexpr unsigned constant_count = sizeof(CullConstants) / sizeof(unsigned);
static_assert(constant_count == 48U);

CullConstants constants(XMFLOAT4X4 const& m, unsigned const stride, DepthPyramid const* depth, bool const frustum) {
    // Extract inward clip planes for mul(float4(world, 1), view_projection) and D3D depth [0, w].
    return {.planes = {XMFLOAT4{m._14 + m._11, m._24 + m._21, m._34 + m._31, m._44 + m._41},
                       XMFLOAT4{m._14 - m._11, m._24 - m._21, m._34 - m._31, m._44 - m._41},
                       XMFLOAT4{m._14 + m._12, m._24 + m._22, m._34 + m._32, m._44 + m._42},
                       XMFLOAT4{m._14 - m._12, m._24 - m._22, m._34 - m._32, m._44 - m._42}, XMFLOAT4{m._13, m._23, m._33, m._43},
                       XMFLOAT4{m._14 - m._13, m._24 - m._23, m._34 - m._33, m._44 - m._43}},
            .stride = stride,
            .frustum = frustum ? 1U : 0U,
            .occlusion = depth ? 1U : 0U,
            .mip_count = depth ? depth->mip_count() : 0U,
            .view_projection = m,
            .viewport = {depth ? depth->width() : 0U, depth ? depth->height() : 0U},
            .pyramid = {depth ? depth->padded_width() : 0U, depth ? depth->padded_height() : 0U}};
}

bool valid_bounds(CullingBounds const& box) {
    return std::isfinite(box.min.x) && std::isfinite(box.min.y) && std::isfinite(box.min.z) && std::isfinite(box.max.x) &&
           std::isfinite(box.max.y) && std::isfinite(box.max.z) && box.min.x <= box.max.x && box.min.y <= box.max.y &&
           box.min.z <= box.max.z;
}
} // namespace

FrustumCulling::FrustumCulling(Device& device, std::filesystem::path const& assets, unsigned const instance_stride)
    : device_(device), assets_(assets), null_depth_(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1U,
                                                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, L"Culling fallback depth"),
      instance_stride_(instance_stride) {
    if (constexpr auto max_element_stride = graphics::d3d_uint<D3D12_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES>();
        instance_stride_ == 0U || instance_stride_ % 4U != 0U || instance_stride_ > max_element_stride) {
        throw std::invalid_argument("The culling instance stride must be a supported nonzero multiple of four bytes.");
    }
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
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV,
         .Descriptor = {.ShaderRegister = 1U, .RegisterSpace = 0U},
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

PipelinePreparation FrustumCulling::poll_pipeline(FramePipelineWorker* worker, FramePlan const& plan, bool wait) {
    bool const wave = plan.effective.wave_culling;
    auto&      variant = wave ? wave_ : scalar_;
    auto&      unused = wave ? scalar_ : wave_;
    unused.job.cancel();
    if (!plan.pass(Stage::Culling).required && !plan.pass(Stage::OcclusionCulling).required) {
        variant.job.cancel();
        return {};
    }
    if (variant.pipeline) {
        return {};
    }
    return variant.job.poll(
        worker, wait, wave ? "Create wave culling pipeline" : "Create scalar culling pipeline",
        [file = assets_ / (wave ? "CullInstances-wave.dxil" : "CullInstances.dxil"), root = root_,
         device = ComPtr<ID3D12Device>(&device_.native()),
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
        [&](NativePipeline result) { variant.pipeline = std::move(result); });
}

FrustumCulling::Publication FrustumCulling::prepare(std::span<CullingBounds const> const  bounds,
                                                    std::span<CullingCommand const> const batches, std::size_t source_count) {
    if (std::max(bounds.size(), source_count) > std::numeric_limits<unsigned>::max() / instance_stride_ ||
        batches.size() > graphics::d3d_uint<D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION>()) {
        throw std::invalid_argument("The scene exceeds the supported culling buffer or batch count.");
    }
    std::size_t published = 0U;
    for (auto const& batch : batches) {
        if (batch.first != published || batch.count == 0U || batch.index_count == 0U || batch.count > bounds.size() - published ||
            batch.source_first > source_count || batch.count > source_count - batch.source_first) {
            throw std::invalid_argument("Culling batches must cover contiguous nonempty ranges of the instance stream.");
        }
        published += batch.count;
    }
    if (published != bounds.size()) {
        throw std::invalid_argument("Culling batches do not cover all published bounds.");
    }
    for (auto const& box : bounds) {
        if (!valid_bounds(box)) {
            throw std::invalid_argument("Culling bounds must be finite and ordered.");
        }
    }

    auto const             stream_bytes = static_cast<unsigned>(bounds.size() * instance_stride_);
    auto const             batch_count = static_cast<unsigned>(batches.size());
    ComPtr<ID3D12Resource> next_bounds;
    ComPtr<ID3D12Resource> next_batches;
    auto                   next_instances = visible_instances_;
    auto                   next_arguments = draw_arguments_;
    bool const             resized = stream_bytes != stream_bytes_ || batch_count != batch_count_;
    if (bounds.empty()) {
        static_cast<void>(next_instances.Reset());
        static_cast<void>(next_arguments.Reset());
    } else {
        // Upload heaps allow the CPU to replace these scene records without a separate graphics submission.
        next_bounds = device_.upload(std::as_bytes(bounds));
        next_batches = device_.upload(std::as_bytes(batches));
        if (resized) {
            auto&          native = device_.native();
            constexpr auto allow_compute_write = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            next_instances =
                graphics::create_buffer(native, stream_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                        L"Camera visible instances", graphics::MemorySubsystem::Visibility, allow_compute_write);
            next_arguments = graphics::create_buffer(native, std::uint64_t{batch_count} * argument_stride, D3D12_HEAP_TYPE_DEFAULT,
                                                     D3D12_RESOURCE_STATE_COMMON, L"Camera indexed indirect draws",
                                                     graphics::MemorySubsystem::Visibility, allow_compute_write);
        }
    }
    return {.bounds = std::move(next_bounds),
            .batches = std::move(next_batches),
            .visible_instances = std::move(next_instances),
            .draw_arguments = std::move(next_arguments),
            .stream_bytes = stream_bytes,
            .input_bytes = static_cast<unsigned>(source_count * instance_stride_),
            .batch_count = batch_count,
            .resized = resized};
}

std::array<ID3D12Resource*, 4U> FrustumCulling::retired_resources(Publication const& publication) const {
    return {bounds_.Get(), batches_.Get(), publication.resized ? visible_instances_.Get() : nullptr,
            publication.resized ? draw_arguments_.Get() : nullptr};
}

void FrustumCulling::publish(Publication publication) {
    bounds_ = std::move(publication.bounds);
    batches_ = std::move(publication.batches);
    visible_instances_ = std::move(publication.visible_instances);
    draw_arguments_ = std::move(publication.draw_arguments);
    stream_bytes_ = publication.stream_bytes;
    input_bytes_ = publication.input_bytes;
    batch_count_ = publication.batch_count;
    if (publication.resized) {
        recorded_ = false;
    }
}

void FrustumCulling::record(ID3D12GraphicsCommandList& list, XMFLOAT4X4 const& view_projection, ID3D12Resource& instances,
                            FrameOptions const& options, DepthPyramid const* depth) {
    if (batch_count_ == 0U) {
        return;
    }
    if (auto const input = instances.GetDesc(); input.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || input.Width < input_bytes_) {
        throw std::invalid_argument("The GPU instance stream does not contain all published culling bounds.");
    }
    Device::transition(list, instances, original_state, compute_input_state);
    Device::transition(list, *visible_instances_.Get(), recorded_ ? original_state : D3D12_RESOURCE_STATE_COMMON, compute_output_state);
    Device::transition(list, *draw_arguments_.Get(), recorded_ ? indirect_state : D3D12_RESOURCE_STATE_COMMON, compute_output_state);

    auto const            frame = constants(view_projection, instance_stride_, depth, options.gpu_frustum_culling);
    ID3D12DescriptorHeap* heaps[]{depth ? depth->heap() : null_depth_.native()};
    list.SetDescriptorHeaps(1U, heaps);
    list.SetComputeRootSignature(root_.Get());
    list.SetPipelineState((options.wave_culling ? wave_ : scalar_).pipeline.Get());
    list.SetComputeRoot32BitConstants(0U, constant_count, &frame, 0U);
    list.SetComputeRootShaderResourceView(1U, instances.GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(2U, bounds_->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(3U, batches_->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(4U, visible_instances_->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(5U, draw_arguments_->GetGPUVirtualAddress());
    list.SetComputeRootDescriptorTable(6U, depth ? depth->view() : null_depth_.gpu(0U));
    list.Dispatch(batch_count_, 1U, 1U);

    Device::transition(list, instances, compute_input_state, original_state);
    Device::transition(list, *visible_instances_.Get(), compute_output_state, original_state);
    Device::transition(list, *draw_arguments_.Get(), compute_output_state, indirect_state);
    recorded_ = true;
}

std::vector<unsigned> FrustumCulling::capture_counts() {
    if (!recorded_ || batch_count_ == 0U) {
        return {};
    }
    auto const bytes = static_cast<std::uint64_t>(batch_count_) * argument_stride;
    auto       readback = graphics::create_buffer(device_.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                                  L"Camera indirect instance count diagnostics", graphics::MemorySubsystem::Diagnostics);
    auto&      list = device_.begin();
    Device::transition(list, *draw_arguments_.Get(), indirect_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0U, draw_arguments_.Get(), 0U, bytes);
    Device::transition(list, *draw_arguments_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, indirect_state);
    device_.submit(true);
    D3D12_RANGE const range{.Begin = 0U, .End = static_cast<SIZE_T>(bytes)};
    void*             mapped = nullptr;
    check(readback->Map(0U, &range, &mapped), "Map indirect instance count diagnostics");
    auto const*           arguments = static_cast<D3D12_DRAW_INDEXED_ARGUMENTS const*>(mapped);
    std::vector<unsigned> counts(batch_count_);
    for (unsigned batch = 0U; batch < batch_count_; ++batch) {
        counts[batch] = arguments[batch].InstanceCount;
    }
    constexpr D3D12_RANGE no_write{.Begin = 0U, .End = 0U};
    readback->Unmap(0U, &no_write);
    return counts;
}

D3D12_VERTEX_BUFFER_VIEW FrustumCulling::vertex_view() const {
    if (visible_instances_ == nullptr) {
        return {};
    }
    return {.BufferLocation = visible_instances_->GetGPUVirtualAddress(), .SizeInBytes = stream_bytes_, .StrideInBytes = instance_stride_};
}

void FrustumCulling::draw(ID3D12GraphicsCommandList& list, unsigned const batch_index, unsigned const command_count) const {
    if (!recorded_ || batch_index >= batch_count_ || command_count == 0 || command_count > batch_count_ - batch_index) {
        throw std::out_of_range("There is no recorded indirect draw for this culling batch.");
    }
    list.ExecuteIndirect(signature_.Get(), command_count, draw_arguments_.Get(), std::uint64_t{batch_index} * argument_stride, nullptr, 0U);
}
} // namespace tajs::renderer
