#include "engine/renderer/reconstruction/fsr_upscaler.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/gpu_markers.h"

#include "engine/core/log.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/frame/frame_plan.h"
#include "thirdparty/amd-fsr-api/api/include/dx12/ffx_api_dx12.h"
#include "thirdparty/amd-fsr-api/upscalers/include/ffx_upscale.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using graphics::Device;
using graphics::FsrApi;
using graphics::check;
using Microsoft::WRL::ComPtr;
constexpr auto sampled = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr auto writable = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

bool same_matrix(XMFLOAT4X4 const& left, XMFLOAT4X4 const& right) { return std::memcmp(&left, &right, sizeof(left)) == 0; }
} // namespace

FsrUpscaler::FsrUpscaler(Device& device, std::filesystem::path const& shaders, graphics::DescriptorHeap const& scene_views,
                         unsigned const output_descriptor)
    : device_(device), shaders_(shaders), scene_views_(scene_views), output_descriptor_(output_descriptor),
      views_(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 6U, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, L"FSR input views",
             graphics::CommandQueue::slot_count) {}

FsrUpscaler::~FsrUpscaler() { destroy_context(); }

void FsrUpscaler::destroy_context() {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.Upscale.DestroyContext", diagnostics::Category::Pipeline);
    if (context_) {
        static_cast<void>(FsrApi::instance().destroy(&context_, nullptr));
        context_ = nullptr;
    }
}

void FsrUpscaler::invalidate(bool const reset) {
    reset_ |= reset;
    settle_ = status_.jitter_phases;
}

bool FsrUpscaler::prepare(unsigned const width, unsigned const height, scene::Camera const& camera, FrameOptions const& requested) {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.Upscale.Prepare", diagnostics::Category::Render);
    bool const was_active = active();
    bool const had_inputs = inputs_ready_;
    inputs_ready_ = false;
    status_.requested_quality = requested.fsr_quality;
    status_.effective_quality = 0U;
    status_.display_width = width;
    status_.display_height = height;
    status_.render_width = width;
    status_.render_height = height;
    status_.unavailable_reason.clear();
    // Frame generation consumes the same depth/motion conversion even when
    // temporal upscaling is disabled. Its presentation provider is independent.
    auto native_inputs = [&] {
        if (!requested.frame_generation || requested.output != Output::Lighting || frame_uses_path_transport(requested) ||
            camera.projection_kind != scene::CameraProjection::Perspective)
            return false;
        bool const changed = context_ || !depth_ || depth_->GetDesc().Width != width || depth_->GetDesc().Height != height;
        if (context_) {
            device_.wait_idle();
            destroy_context();
        }
        create_pipeline();
        status_.render_width = width;
        status_.render_height = height;
        status_.jitter_phases = 1U;
        if (changed)
            create_targets();
        inputs_ready_ = true;
        if (changed || !had_inputs) {
            have_view_ = false;
            invalidate();
        }
        return false;
    };
    if (requested.fsr_quality == 0U) {
        failed_configuration_ = false; // An explicit off/on cycle can retry a failed provider.
        return native_inputs();
    }
    if (requested.output != Output::Lighting) {
        status_.unavailable_reason = "Reference and diagnostic outputs bypass FSR.";
        return native_inputs();
    }
    if (frame_uses_path_transport(requested)) {
        status_.unavailable_reason = "Progressive path accumulation uses its own reconstruction.";
        return native_inputs();
    }
    if (camera.projection_kind != scene::CameraProjection::Perspective) {
        status_.unavailable_reason = "FSR requires a perspective camera.";
        return native_inputs();
    }
    auto const& api = FsrApi::instance();
    if (!api.available()) {
        status_.unavailable_reason = api.error();
        return native_inputs();
    }
    bool const infinite = camera.far_distance_m == 0.0F;
    if (configured_width_ == width && configured_height_ == height && configured_quality_ == requested.fsr_quality &&
        configured_infinite_ == infinite && context_) {
        auto const desc = depth_->GetDesc();
        status_.render_width = static_cast<unsigned>(desc.Width);
        status_.render_height = desc.Height;
        inputs_ready_ = true;
        status_.effective_quality = requested.fsr_quality;
        if (!was_active)
            invalidate();
        return true;
    }
    if (configured_width_ == width && configured_height_ == height && configured_quality_ == requested.fsr_quality &&
        configured_infinite_ == infinite && failed_configuration_) {
        status_.unavailable_reason = configuration_error_;
        return native_inputs();
    }
    failed_configuration_ = false;
    // Providers retain internal resources referenced by previously submitted
    // lists. Context destruction is legal only after this queue has retired.
    if (context_)
        device_.wait_idle();
    destroy_context();
    configured_width_ = width;
    configured_height_ = height;
    configured_quality_ = requested.fsr_quality;
    configured_infinite_ = infinite;
    try {
        ffxQueryDescUpscaleGetRenderResolutionFromQualityMode resolution{};
        resolution.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE;
        resolution.displayWidth = width;
        resolution.displayHeight = height;
        resolution.qualityMode = std::clamp(requested.fsr_quality, 1U, 5U) - 1U;
        resolution.pOutRenderWidth = &status_.render_width;
        resolution.pOutRenderHeight = &status_.render_height;
        FsrApi::check(api.query(nullptr, &resolution.header), "Query FSR render resolution");
        if (status_.render_width == 0U || status_.render_height == 0U || status_.render_width > width || status_.render_height > height)
            throw std::runtime_error("The FSR provider returned an invalid render resolution.");
        ffxCreateBackendDX12Desc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        backend.device = &device_.native();
        ffxCreateContextDescUpscale create{};
        create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        create.header.pNext = &backend.header;
        create.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE |
                       FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION;
        if (infinite)
            create.flags |= FFX_UPSCALE_ENABLE_DEPTH_INFINITE;
        create.maxRenderSize = {status_.render_width, status_.render_height};
        create.maxUpscaleSize = {width, height};
        FsrApi::check(api.create(&context_, &create.header, nullptr), "Create FSR upscaler");
        status_.provider = api.provider(context_);
        std::int32_t                           phases = 0;
        ffxQueryDescUpscaleGetJitterPhaseCount phase{};
        phase.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT;
        phase.renderWidth = status_.render_width;
        phase.displayWidth = width;
        phase.pOutPhaseCount = &phases;
        FsrApi::check(api.query(&context_, &phase.header), "Query FSR jitter phase count");
        if (phases < 1 || phases > 1024)
            throw std::runtime_error("The FSR provider returned an invalid jitter phase count.");
        status_.jitter_phases = static_cast<unsigned>(phases);
        create_pipeline();
        create_targets();
        inputs_ready_ = true;
        status_.effective_quality = requested.fsr_quality;
        phase_ = 0U;
        have_view_ = false;
        last_frame_ = {};
        invalidate();
        core::log(core::LogLevel::Info, "renderer", "FSR upscaling: " + status_.provider);
        return true;
    } catch (std::exception const& error) {
        destroy_context();
        status_.render_width = width;
        status_.render_height = height;
        status_.unavailable_reason = error.what();
        configuration_error_ = status_.unavailable_reason;
        failed_configuration_ = true;
        core::log(core::LogLevel::Warning, "renderer", "FSR upscaling unavailable: " + status_.unavailable_reason);
        return native_inputs();
    }
}

void FsrUpscaler::create_pipeline() {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.Upscale.CreatePipeline", diagnostics::Category::Pipeline);
    if (pipeline_)
        return;
    D3D12_DESCRIPTOR_RANGE const ranges[]{{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                           .NumDescriptors = 3U,
                                           .BaseShaderRegister = 0U,
                                           .RegisterSpace = 0U,
                                           .OffsetInDescriptorsFromTableStart = 0U},
                                          {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                                           .NumDescriptors = 3U,
                                           .BaseShaderRegister = 0U,
                                           .RegisterSpace = 0U,
                                           .OffsetInDescriptorsFromTableStart = 0U}};
    D3D12_ROOT_PARAMETER const   parameters[]{{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV,
                                               .Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 0U},
                                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                              {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                               .DescriptorTable = {1U, &ranges[0]},
                                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                              {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                               .DescriptorTable = {1U, &ranges[1]},
                                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
    D3D12_ROOT_SIGNATURE_DESC    desc{};
    desc.NumParameters = 3U;
    desc.pParameters = parameters;
    ComPtr<ID3DBlob> serialized, errors;
    check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize FSR input signature");
    check(device_.native().CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
          "Create FSR input signature");
    auto const                        shader = graphics::load_shader(shaders_ / "PrepareFsrInputs.dxil");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = root_.Get();
    pipeline.CS = {shader.data(), shader.size()};
    check(device_.native().CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)), "Create FSR input pipeline");
}

void FsrUpscaler::create_targets() {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.Upscale.CreateTargets", diagnostics::Category::Memory);
    auto make = [&](DXGI_FORMAT const format, wchar_t const* name, bool const display = false) {
        return graphics::create_texture_2d(device_.native(), display ? status_.display_width : status_.render_width,
                                           display ? status_.display_height : status_.render_height, format,
                                           D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, display ? pixel : sampled, nullptr, name,
                                           graphics::MemorySubsystem::Reconstruction);
    };
    auto            output = make(DXGI_FORMAT_R16G16B16A16_FLOAT, L"FSR reconstructed scene", true);
    auto            motion = make(DXGI_FORMAT_R32G32_FLOAT, L"FSR motion vectors");
    auto            depth = make(DXGI_FORMAT_R32_FLOAT, L"FSR camera depth");
    auto            reactive = make(DXGI_FORMAT_R8_UNORM, L"FSR reactive coverage");
    ID3D12Resource* retired[]{output_.Get(), motion_.Get(), depth_.Get(), reactive_.Get()};
    device_.defer_release(retired);
    output_ = std::move(output);
    motion_ = std::move(motion);
    depth_ = std::move(depth);
    reactive_ = std::move(reactive);
    frame_layout::shader_view(device_.native(), *output_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, scene_views_.cpu(output_descriptor_));
    ID3D12Resource* destinations[]{motion_.Get(), depth_.Get(), reactive_.Get()};
    for (unsigned i = 0U; i < 3U; ++i) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
        view.Format = destinations[i]->GetDesc().Format;
        view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device_.native().CreateUnorderedAccessView(destinations[i], nullptr, &view, views_.cpu(i + 3U));
    }
}

XMMATRIX FsrUpscaler::begin(XMMATRIX const& projection, scene::Camera const& camera, FrameOptions const& options) {
    if (!inputs_ready_)
        return projection;
    XMFLOAT4X4 stable{};
    auto const unjittered = camera.projection(static_cast<float>(status_.display_width) / static_cast<float>(status_.display_height));
    XMStoreFloat4x4(&stable, camera.view() * unjittered);
    if (!have_view_ || !same_matrix(stable, stable_view_))
        settle_ = status_.jitter_phases;
    if (have_view_ &&
        (!same_temporal_lighting_inputs(options, previous_options_) || camera.near_distance_m != previous_camera_.near_distance_m ||
         camera.far_distance_m != previous_camera_.far_distance_m || camera.vertical_fov_degrees != previous_camera_.vertical_fov_degrees ||
         camera.aspect_ratio != previous_camera_.aspect_ratio || camera.reflected_y != previous_camera_.reflected_y)) {
        invalidate();
    }
    stable_view_ = stable;
    previous_camera_ = camera;
    previous_options_ = options;
    have_view_ = true;
    auto const now = std::chrono::steady_clock::now();
    delta_ms_ = last_frame_ == std::chrono::steady_clock::time_point{}
                    ? 16.666667F
                    : std::clamp(std::chrono::duration<float, std::milli>(now - last_frame_).count(), 0.01F, 100.0F);
    last_frame_ = now;
    if (!active()) {
        XMFLOAT4X4 supplied{}, base{};
        XMStoreFloat4x4(&supplied, projection);
        XMStoreFloat4x4(&base, unjittered);
        jitter_ = {(supplied._31 - base._31) * static_cast<float>(status_.render_width) * 0.5F,
                   -(supplied._32 - base._32) * static_cast<float>(status_.render_height) * 0.5F};
        return projection;
    }
    ffxQueryDescUpscaleGetJitterOffset query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET;
    query.index = static_cast<std::int32_t>(phase_);
    query.phaseCount = static_cast<std::int32_t>(status_.jitter_phases);
    query.pOutX = &jitter_.x;
    query.pOutY = &jitter_.y;
    FsrApi::check(FsrApi::instance().query(&context_, &query.header), "Query FSR camera jitter");
    // Pixel coordinates point downward; clip-space Y points upward.
    return projection * XMMatrixTranslation(2.0F * jitter_.x / static_cast<float>(status_.render_width),
                                            -2.0F * jitter_.y / static_cast<float>(status_.render_height), 0.0F);
}

void FsrUpscaler::record(ID3D12GraphicsCommandList& list, D3D12_GPU_VIRTUAL_ADDRESS const frame_constants, ID3D12Resource& color,
                         ID3D12Resource& depth, ID3D12Resource& motion, scene::Camera const& camera, FrameOptions const& options,
                         std::uint64_t frame_id) {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.Upscale.Record", diagnostics::Category::Render);
    graphics::GpuEventScope marker(list, "FSR.Upscale", frame_id);
    if (!inputs_ready_)
        throw std::logic_error("Prepare FSR inputs before dispatch.");
    frame_layout::shader_view(device_.native(), color, color.GetDesc().Format, views_.cpu(0U));
    frame_layout::shader_view(device_.native(), depth, DXGI_FORMAT_R32_FLOAT, views_.cpu(1U));
    frame_layout::shader_view(device_.native(), motion, motion.GetDesc().Format, views_.cpu(2U));
    views_.begin_frame(device_.command_slot());
    Device::transition(list, color, pixel, sampled);
    Device::transition(list, depth, frame_layout::sampled_depth, sampled);
    Device::transition(list, motion, pixel, sampled);
    ID3D12Resource* inputs[]{motion_.Get(), depth_.Get(), reactive_.Get()};
    for (auto* input : inputs)
        Device::transition(list, *input, sampled, writable);
    auto* heap = views_.native();
    list.SetDescriptorHeaps(1U, &heap);
    list.SetComputeRootSignature(root_.Get());
    list.SetPipelineState(pipeline_.Get());
    list.SetComputeRootConstantBufferView(0U, frame_constants);
    list.SetComputeRootDescriptorTable(1U, views_.gpu(0U));
    list.SetComputeRootDescriptorTable(2U, views_.gpu(3U));
    list.Dispatch((status_.render_width + 7U) / 8U, (status_.render_height + 7U) / 8U, 1U);
    for (auto* input : inputs)
        Device::transition(list, *input, writable, sampled);
    if (!active()) {
        Device::transition(list, color, sampled, pixel);
        Device::transition(list, depth, sampled, frame_layout::sampled_depth);
        Device::transition(list, motion, sampled, pixel);
        last_reset_ = reset_;
        reset_ = false;
        settle_ = 0U;
        return;
    }
    Device::transition(list, *output_.Get(), pixel, writable);
    ffxDispatchDescUpscale dispatch{};
    dispatch.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    dispatch.commandList = &list;
    dispatch.color = ffxApiGetResourceDX12(&color);
    dispatch.depth = ffxApiGetResourceDX12(depth_.Get());
    dispatch.motionVectors = ffxApiGetResourceDX12(motion_.Get());
    dispatch.reactive = ffxApiGetResourceDX12(reactive_.Get());
    dispatch.transparencyAndComposition = dispatch.reactive;
    dispatch.output = ffxApiGetResourceDX12(output_.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    dispatch.jitterOffset = {jitter_.x, jitter_.y};
    dispatch.motionVectorScale = {static_cast<float>(status_.render_width), static_cast<float>(status_.render_height)};
    dispatch.renderSize = {status_.render_width, status_.render_height};
    dispatch.upscaleSize = {status_.display_width, status_.display_height};
    dispatch.enableSharpening = options.fsr_sharpness > 0.0F;
    dispatch.sharpness = std::clamp(options.fsr_sharpness, 0.0F, 1.0F);
    dispatch.frameTimeDelta = delta_ms_;
    dispatch.preExposure = 1.0F;
    dispatch.reset = reset_;
    dispatch.cameraNear = camera.near_distance_m;
    dispatch.cameraFar = configured_infinite_ ? std::numeric_limits<float>::infinity() : camera.far_distance_m;
    dispatch.cameraFovAngleVertical = XMConvertToRadians(camera.vertical_fov_degrees);
    dispatch.viewSpaceToMetersFactor = 1.0F;
    FsrApi::check(FsrApi::instance().dispatch(&context_, &dispatch.header), "Dispatch FSR upscaling");
    Device::transition(list, *output_.Get(), writable, pixel);
    Device::transition(list, color, sampled, pixel);
    Device::transition(list, depth, sampled, frame_layout::sampled_depth);
    Device::transition(list, motion, sampled, pixel);
    last_reset_ = reset_;
    status_.resets += reset_ ? 1U : 0U;
    ++status_.frames;
    phase_ = (phase_ + 1U) % status_.jitter_phases;
    if (settle_ != 0U)
        --settle_;
    reset_ = false;
}
} // namespace tajs::renderer
