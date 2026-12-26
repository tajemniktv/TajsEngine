#include "engine/graphics/d3d12/device.h"
#include "engine/core/log.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/adapter_identity.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/resources/resource.h"

#include <d3d12sdklayers.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <format>
#include <stdexcept>

// This translation unit is pulled into every executable that constructs a Device.
// The D3D12 loader reads these exports from the executable, not from a dependent DLL.
extern "C" {
__declspec(dllexport) extern UINT const  D3D12SDKVersion = TAJS_D3D12_SDK_VERSION;
__declspec(dllexport) extern char const* D3D12SDKPath = ".\\D3D12\\";
}

namespace tajs::graphics {
namespace {
using Microsoft::WRL::ComPtr;

D3D_SHADER_MODEL supported_shader_model(Device const& device) {
    // Older runtimes reject a newer enum value, rather than returning their maximum.
    for (auto const requested : {D3D_SHADER_MODEL_6_10, D3D_SHADER_MODEL_6_9, D3D_SHADER_MODEL_6_8}) {
        D3D12_FEATURE_DATA_SHADER_MODEL model{.HighestShaderModel = requested};
        auto const status = device.check_feature_support(D3D12_FEATURE_SHADER_MODEL, &model, d3d_uint<sizeof(model)>());
        if (status == E_INVALIDARG) {
            continue;
        }
        check(status, "Query shader model");
        return model.HighestShaderModel;
    }
    return D3D_SHADER_MODEL_5_1;
}

DeviceCapabilities read_capabilities(Device const& device, D3D_SHADER_MODEL shader_model) {
    DeviceCapabilities result;
    result.shader_model = shader_model;
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    check(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS, &options, d3d_uint<sizeof(options)>()), "Query resource binding tier");
    result.resource_binding = options.ResourceBindingTier;
    result.direct_heap_indexing =
        options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3 && result.shader_model >= D3D_SHADER_MODEL_6_6;
    result.conservative_rasterization = options.ConservativeRasterizationTier;
    result.tiled_resources = options.TiledResourcesTier;
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 raster{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS3, &raster, d3d_uint<sizeof(raster)>()))) {
        result.barycentrics = raster.BarycentricsSupported != FALSE;
        result.copy_timestamps = raster.CopyQueueTimestampQueriesSupported != FALSE;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 shading{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS6, &shading, d3d_uint<sizeof(shading)>()))) {
        result.variable_shading_rate = shading.VariableShadingRateTier;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS9 atomics{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS9, &atomics, d3d_uint<sizeof(atomics)>()))) {
        result.int64_atomics = atomics.AtomicInt64OnTypedResourceSupported != FALSE;
    }
    D3D12_FEATURE_DATA_FORMAT_SUPPORT typed{};
    typed.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_FORMAT_SUPPORT, &typed, d3d_uint<sizeof(typed)>()))) {
        result.typed_uav_rgba16 = (typed.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 waves{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS1, &waves, d3d_uint<sizeof(waves)>()))) {
        result.wave_operations = waves.WaveOps != FALSE;
        result.wave_lane_minimum = waves.WaveLaneCountMin;
        result.wave_lane_maximum = waves.WaveLaneCountMax;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS4 arithmetic{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS4, &arithmetic, d3d_uint<sizeof(arithmetic)>()))) {
        result.native_16bit_operations = arithmetic.Native16BitShaderOpsSupported != FALSE;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 rays{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS5, &rays, d3d_uint<sizeof(rays)>()))) {
        result.raytracing = rays.RaytracingTier;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 meshes{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS7, &meshes, d3d_uint<sizeof(meshes)>()))) {
        result.mesh_shaders = meshes.MeshShaderTier;
        result.sampler_feedback = meshes.SamplerFeedbackTier;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 barriers{};
    if (SUCCEEDED(device.check_feature_support(D3D12_FEATURE_D3D12_OPTIONS12, &barriers, d3d_uint<sizeof(barriers)>()))) {
        result.enhanced_barriers = barriers.EnhancedBarriersSupported != FALSE;
    }
    result.gpu_descriptor_copy = result.resource_binding >= D3D12_RESOURCE_BINDING_TIER_4 && result.enhanced_barriers;
    return result;
}
}

void check(HRESULT const result, char const* operation) {
    if (FAILED(result)) {
        auto const message = std::format("{} failed (HRESULT 0x{:08X}).", operation, static_cast<unsigned>(result));
        core::log(core::LogLevel::Error, "d3d12", message);
        throw std::runtime_error(message);
    }
}

void warm_validation_pipeline(ID3D12Device& device, ID3D12PipelineState& pipeline) {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Pipeline.Validation", diagnostics::Category::Pipeline);
    // Some drivers compile the patched shader at the first bind even when
    // validation requests front-loaded creation. Never submit this list.
    constexpr auto                    type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandAllocator>    allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    check(device.CreateCommandAllocator(type, IID_PPV_ARGS(&allocator)), "Create validation command allocator");
    check(device.CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "Create validation command list");
    list->SetPipelineState(&pipeline);
    check(list->Close(), "Close validation command list");
}

Device::Device(bool const validation) : Device(validation ? ValidationMode::Gpu : ValidationMode::Default) {}

Device::Device(ValidationMode const validation) {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Device.Create", diagnostics::Category::Startup);
    diagnostics_status_.requested = graphics_diagnostics_options();
    bool const validate_gpu = validation == ValidationMode::Gpu || diagnostics_status_.requested.gpu_validation;
    bool const validate_api = validation != ValidationMode::Default || diagnostics_status_.requested.api_validation || validate_gpu;
    enable_device_removed_diagnostics(diagnostics_status_);
    bool debug_layer = false;
    bool request_debug_layer = validate_api;
#ifdef TAJS_D3D12_DEBUG_LAYER_DEFAULT
    request_debug_layer = true;
#endif
    if (request_debug_layer) {
        ComPtr<ID3D12Debug1> debug;
        HRESULT const        result = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
        if (validate_api) {
            check(result, "Enable D3D12 Graphics Tools");
        }
        if (SUCCEEDED(result)) {
            debug->EnableDebugLayer();
            debug_layer = true;
            diagnostics_status_.api_validation = true;
            diagnostics_status_.gpu_validation = validate_gpu;
            if (validate_api) {
                debug->SetEnableGPUBasedValidation(validate_gpu ? TRUE : FALSE);
            }
        } else {
            core::log(core::LogLevel::Warning, "d3d12", "Debug layer unavailable. Install Windows Graphics Tools to enable it.");
        }
    }

    check(CreateDXGIFactory2(0U, IID_PPV_ARGS(&factory_)), "Create DXGI factory");
    D3D_SHADER_MODEL shader_model = D3D_SHADER_MODEL_5_1;
    // Keep DXGI's default adapter order. Ignore software entries even on
    // systems that expose a software adapter in the normal enumeration.
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> candidate;
        auto const            status = factory_->EnumAdapters1(index, &candidate);
        if (status == DXGI_ERROR_NOT_FOUND) {
            throw std::runtime_error(
                "TajsEngine requires a hardware adapter with Direct3D 12, Shader Model 6.8, Resource Binding Tier 3 (bindless materials) and enhanced barriers.");
        }
        check(status, "Enumerate graphics adapters");
        DXGI_ADAPTER_DESC1 desc{};
        check(candidate->GetDesc1(&desc), "Query graphics adapter");
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0U) {
            continue;
        }
        HRESULT const created = D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_));
        if (created == DXGI_ERROR_UNSUPPORTED) {
            continue;
        }
        check(created, "Create D3D12 device");
        shader_model = supported_shader_model(*this);
        if (shader_model < D3D_SHADER_MODEL_6_8) {
            core::log_format(core::LogLevel::Info, "d3d12", "Skipping adapter {} with Shader Model {}.{} (requires 6.8)", index,
                             static_cast<unsigned>(shader_model) >> 4U, static_cast<unsigned>(shader_model) & 15U);
            device_.Reset();
            continue;
        }
        capabilities_ = read_capabilities(*this, shader_model);
        if (!capabilities_.direct_heap_indexing) {
            core::log_format(core::LogLevel::Info, "d3d12",
                             "Skipping adapter {} with Resource Binding Tier {}. Bindless materials require Tier 3 or higher.", index,
                             static_cast<unsigned>(capabilities_.resource_binding));
            device_.Reset();
            continue;
        }
        if (!capabilities_.enhanced_barriers) {
            core::log_format(core::LogLevel::Info, "d3d12", "Skipping adapter {} without enhanced barriers", index);
            device_.Reset();
            continue;
        }
        check(candidate.As(&adapter_), "Query D3D12 adapter");
        break;
    }
    allocator_ = initialize_resource_accounting(native(), *adapter_.Get());
    if (validate_api) {
        check(device_.As(&info_), "Get D3D12 debug messages");
    }

    static_cast<void>(commands_.emplace(*device_.Get()));
    core::log_format(core::LogLevel::Info, "d3d12", "Hardware device ready | debug layer {} | GPU validation {}",
                     debug_layer ? "on" : "off", validate_gpu ? "on" : "off");
    core::log_format(core::LogLevel::Info, "d3d12",
                     "Agility SDK {} | Shader Model {}.{} (compiled 6.8) | binding tier {} | waves {} ({}-{} lanes) | DXR {} | mesh {}",
                     TAJS_D3D12_SDK_VERSION, static_cast<unsigned>(capabilities_.shader_model) >> 4U,
                     static_cast<unsigned>(capabilities_.shader_model) & 15U, static_cast<unsigned>(capabilities_.resource_binding),
                     capabilities_.wave_operations ? "on" : "off", capabilities_.wave_lane_minimum, capabilities_.wave_lane_maximum,
                     static_cast<unsigned>(capabilities_.raytracing), static_cast<unsigned>(capabilities_.mesh_shaders));
    DXGI_ADAPTER_DESC description{};
    if (adapter_ != nullptr && SUCCEEDED(adapter_->GetDesc(&description))) {
        constexpr unsigned mib = 1024U * 1024U;
        core::log_format(core::LogLevel::Info, "d3d12", "Adapter vendor 0x{:04X}, device 0x{:04X}, {} MiB dedicated video memory",
                         description.VendorId, description.DeviceId, description.DedicatedVideoMemory / mib);
    }
}

std::map<std::string, std::string, std::less<>> adapter_identity(LUID luid) {
    Microsoft::WRL::ComPtr<IDXGIFactory4>           factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1>           adapter;
    std::map<std::string, std::string, std::less<>> result;
    result["device"] = std::format("{:08x}:{:08x}", static_cast<unsigned>(luid.HighPart), luid.LowPart);
    result["driver"] = "unavailable";
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))) {
        return result;
    }
    DXGI_ADAPTER_DESC1 description{};
    char               name[sizeof(description.Description) * 2]{};
    if (SUCCEEDED(adapter->GetDesc1(&description)) &&
        WideCharToMultiByte(CP_UTF8, 0, description.Description, -1, name, sizeof(name), nullptr, nullptr) > 0) {
        result["device"] = std::format("{};vendor={:04x};device={:04x};subsystem={:08x};revision={}", name, description.VendorId,
                                       description.DeviceId, description.SubSysId, description.Revision);
    }
    LARGE_INTEGER version{};
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version))) {
        auto const value = static_cast<std::uint64_t>(version.QuadPart);
        result["driver"] =
            std::format("{}.{}.{}.{}", (value >> 48U) & 0xffffU, (value >> 32U) & 0xffffU, (value >> 16U) & 0xffffU, value & 0xffffU);
    }
    return result;
}

Device::~Device() {
    if (commands_) {
        try {
            commands_->wait_idle();
            copy_queue_.wait_idle();
        } catch (...) {
            // GPU removal has already invalidated the queued work.
        }
    }
}

HRESULT Device::check_feature_support(D3D12_FEATURE const feature, void* const data, UINT const size) const {
    // The application owns and ships this exact runtime version. Version-aware
    // queries preserve tier growth without relying on deprecated capability clamping.
    return device_->CheckFeatureSupport1(feature, data, size, TAJS_D3D12_SDK_VERSION);
}

std::uint64_t Device::timestamp_frequency() const { return commands_->timestamp_frequency(); }

std::optional<VideoMemoryBudget> Device::video_memory_budget(DXGI_MEMORY_SEGMENT_GROUP const segment) const {
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (adapter_ == nullptr || FAILED(adapter_->QueryVideoMemoryInfo(0U, segment, &info))) {
        return std::nullopt;
    }
    return VideoMemoryBudget{.budget_bytes = info.Budget,
                             .usage_bytes = info.CurrentUsage,
                             .available_for_reservation_bytes = info.AvailableForReservation,
                             .reserved_bytes = info.CurrentReservation};
}

GpuMemorySnapshot Device::gpu_memory_snapshot() const {
    return sample_gpu_memory(native(), video_memory_budget(), video_memory_budget(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL));
}

void Device::set_streaming_allocation_limit(std::uint64_t bytes) { graphics::set_streaming_allocation_limit(native(), bytes); }
void Device::set_residency_policy(ResidencyPolicy const& policy) { graphics::set_residency_policy(native(), policy); }

ID3D12GraphicsCommandList& Device::begin() try {
    copy_queue_.collect();
    return commands_->begin();
} catch (DeviceRemovedError const&) {
    throw;
} catch (...) {
    check_device_removed(native(), "Begin graphics commands");
    throw;
}

ID3D12GraphicsCommandList* Device::try_begin_frame() try {
    // A completed copy can be the last owner of discarded detail. Waiting
    // for another upload to collect it can block that very upload.
    copy_queue_.collect();
    return commands_->try_begin();
} catch (...) {
    check_device_removed(native(), "Begin graphics commands");
    throw;
}

void Device::submit(bool const wait) { submit_to(nullptr, false, wait); }

void Device::submit(SwapChain& surface, bool const vsync, bool const wait) { submit_to(&surface, vsync, wait); }

void Device::submit_to(SwapChain* surface, bool const vsync, bool const wait) try {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Device.Submit", diagnostics::Category::Submit);
    if (back_buffer_recording_) {
        throw std::logic_error("End back-buffer composition before submitting graphics commands.");
    }
    try {
        commands_->execute();
    } catch (DeviceRemovedError const&) {
        throw;
    } catch (...) {
        check_device_removed(native(), "Submit graphics commands");
        validate(true);
        throw;
    }
    HRESULT present_result = S_OK;
    try {
        if (surface)
            present_result = surface->present(vsync, commands_->last_submission_snapshot());
    } catch (...) {
        check_device_removed(native(), "Present window frame");
        commands_->note_submission_error(SubmissionError::Presentation);
        // Execute already happened. Publish a fence if possible, but never turn
        // a thrown Present into cancellation or discard its in-flight resources.
        try {
            commands_->retire(false);
            if (surface)
                surface->last_submission_ = commands_->last_submission();
        } catch (...) {
        }
        throw;
    }
    if (FAILED(present_result)) {
        check_device_removed(native(), "Present window frame");
        commands_->note_submission_error(SubmissionError::Presentation, present_result);
    }
    try {
        commands_->retire(wait);
    } catch (DeviceRemovedError const&) {
        throw;
    } catch (...) {
        check_device_removed(native(), "Retire graphics commands");
        throw;
    }
    if (surface) {
        surface->last_submission_ = commands_->last_submission();
        advance_allocator_frame(*allocator_);
    }
    if (FAILED(present_result)) {
        commands_->collect_diagnostics();
        check_device_removed(native(), "Present window frame");
        check(present_result, "Present window frame");
    }
    try {
        validate(wait);
    } catch (...) {
        commands_->note_submission_error(SubmissionError::Validation);
        commands_->collect_diagnostics();
        throw;
    }
    commands_->collect_diagnostics();
} catch (DeviceRemovedError const& failure) {
    commands_->quarantine_device(failure.reason());
    copy_queue_.quarantine_device(failure.reason());
    throw;
}

void Device::wait_idle() {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Device.WaitIdle", diagnostics::Category::Wait);
    commands_->wait_idle();
    // A canceled copy can have a native mapping fence and no direct reader.
    copy_queue_.wait_idle();
    validate(true);
}

void Device::enqueue_wait(ID3D12Fence& fence, std::uint64_t const value) {
    HRESULT const result = commands_->native().Wait(&fence, value);
    auto event = diagnostics::make_event(diagnostics::EventKind::GpuDependency, diagnostics::Category::Submit, "GPU.Queue.Dependency");
    event.related_id = diagnostics_queue_id();
    event.payload[0] = value;
    event.payload[1] = static_cast<std::uint32_t>(result);
    event.status = SUCCEEDED(result) ? diagnostics::Status::Valid : diagnostics::Status::Error;
    static_cast<void>(diagnostics::record(event));
    check(result, "Queue graphics dependency");
}

void Device::validate(bool const clear) {
    if (info_ == nullptr) {
        return;
    }
    UINT64 const count = info_->GetNumStoredMessages();
    for (UINT64 index = validation_cursor_; index < count; ++index) {
        SIZE_T size = 0U;
        check(info_->GetMessage(index, nullptr, &size), "Read D3D12 message size");
        std::vector<std::byte> storage(size);
        auto*                  message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        check(info_->GetMessage(index, message, &size), "Read D3D12 debug message");
        // The signed FSR 3 compatibility provider uses this still-valid legacy
        // query. Agility 722 reports it as deprecated; it is not a GPU command,
        // resource-state, or descriptor error. Preserve the exact advisory in
        // the log while all other warnings/errors retain the strict gate.
        if (message->ID == D3D12_MESSAGE_ID_DEPRECATED_API &&
            std::string_view(message->pDescription)
                .starts_with("ID3D12Device::CheckFeatureSupport is superseded by ID3D12Device16::CheckFeatureSupport1.")) {
            // The provider can repeat this advisory for every feature it queries.
            static std::atomic_flag reported;
            if (!reported.test_and_set(std::memory_order_relaxed))
                core::log(core::LogLevel::Info, "d3d12.compatibility", message->pDescription);
            continue;
        }
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
            auto const report = std::format("D3D12 validation #{}: {}", static_cast<int>(message->ID), message->pDescription);
            auto const level = message->Severity == D3D12_MESSAGE_SEVERITY_WARNING ? core::LogLevel::Warning : core::LogLevel::Error;
            core::log(level, "d3d12", report);
            throw std::runtime_error(report);
        }
    }
    validation_cursor_ = count;
    if (clear) {
        info_->ClearStoredMessages();
        validation_cursor_ = 0U;
    }
}

bool Device::try_resize_surface(SwapChain& surface, unsigned const width, unsigned const height) try {
    if (!surface.needs_resize(width, height)) {
        return true;
    }
    if (!submission_complete(surface.last_submission_)) {
        return false;
    }
    surface.resize(width, height);
    return true;
} catch (...) {
    check_device_removed(native(), "Resize swap chain");
    throw;
}

std::unique_ptr<SwapChain> Device::create_presentation_surface(HWND window) {
    return std::make_unique<SwapChain>(native(), *factory_.Get(), commands_->native(), window, color_format);
}

D3D12_CPU_DESCRIPTOR_HANDLE Device::begin_back_buffer(SwapChain& surface) {
    if (back_buffer_recording_) {
        throw std::logic_error("End the current back-buffer composition before beginning another one.");
    }
    transition(recording_list(), surface.back_buffer(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    back_buffer_recording_ = &surface;
    return surface.back_buffer_rtv();
}

void Device::end_back_buffer() {
    if (!back_buffer_recording_) {
        throw std::logic_error("No window back buffer is open for composition.");
    }
    transition(recording_list(), back_buffer_recording_->back_buffer(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    back_buffer_recording_ = nullptr;
}

void Device::copy_to_back_buffer(SwapChain& surface, ID3D12Resource& source) {
    if (back_buffer_recording_) {
        throw std::logic_error("End the current back-buffer composition before copying to a back buffer.");
    }
    auto& list = recording_list();
    auto& destination = surface.back_buffer();
    transition(list, destination, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyResource(&destination, &source);
    transition(list, destination, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
}

ComPtr<ID3D12Resource> Device::upload(std::span<std::byte const> bytes) const {
    auto resource = create_buffer(native(), bytes.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, L"CPU staging",
                                  graphics::MemorySubsystem::Upload);
    constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
    void*                 mapped = nullptr;
    check(resource->Map(0U, &no_read, &mapped), "Map upload buffer");
    static_cast<void>(std::ranges::copy(bytes, static_cast<std::byte*>(mapped)));
    D3D12_RANGE const written{.Begin = 0U, .End = bytes.size()};
    resource->Unmap(0U, &written);
    return resource;
}

ComPtr<ID3D12Resource> Device::stage_upload(std::uint64_t const bytes) {
    if (bytes == 0U) {
        throw std::invalid_argument("An upload submission requires a nonempty staging arena.");
    }
    commands_->prepare_slot();
    constexpr std::uint64_t max_pooled_bytes = 16U * 1024U * 1024U;
    auto&                   pooled = staging_[command_slot()];
    ComPtr<ID3D12Resource>  resource;
    if (bytes > max_pooled_bytes) {
        resource = create_buffer(native(), bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, L"Large upload staging",
                                 graphics::MemorySubsystem::Upload);
        ++staging_stats_.transient_allocations;
    } else {
        if (auto const old_capacity = pooled != nullptr ? pooled->GetDesc().Width : 0U; bytes > old_capacity) {
            auto const capacity = std::bit_ceil(std::max<std::uint64_t>(bytes, 64U * 1024U));
            pooled = create_buffer(native(), capacity, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                   L"Reusable upload staging", graphics::MemorySubsystem::Upload);
            staging_stats_.reusable_capacity_bytes += capacity - old_capacity;
            ++staging_stats_.reusable_allocations;
        } else {
            ++staging_stats_.reuses;
        }
        resource = pooled;
    }
    staging_stats_.staged_bytes += bytes;
    return resource;
}

void Device::retain_upload_targets(std::span<ID3D12Resource* const> const resources) { commands_->keep_alive(resources); }

void Device::defer_release(std::span<ID3D12Resource* const> const resources) { commands_->defer_release(resources); }

UploadStagingStats Device::upload_staging_stats() const {
    auto stats = staging_stats_;
    stats.deferred_resources = commands_->retired_resource_count();
    copy_queue_.append_stats(stats);
    return stats;
}

std::vector<std::uint8_t> Device::read_rgba(ID3D12Resource& image, D3D12_RESOURCE_STATES const current_state) {
    if (image.GetDesc().Format != color_format) {
        throw std::invalid_argument("Preview readback requires an RGBA8 UNORM texture.");
    }
    return read_texture_2d(image, current_state);
}

std::vector<std::uint8_t> Device::read_texture_2d(ID3D12Resource& image, D3D12_RESOURCE_STATES const current_state) {
    static_cast<void>(begin());
    try {
        auto const readback = record_texture_readback(image, current_state);
        submit();
        return readback.pixels();
    } catch (...) {
        if (is_recording()) {
            cancel_recording();
        }
        throw;
    }
}

TextureReadback Device::record_texture_readback(ID3D12Resource& image, D3D12_RESOURCE_STATES const current_state) {
    auto&      list = recording_list();
    auto const desc = image.GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || static_cast<UINT>(desc.DepthOrArraySize) != 1U ||
        desc.SampleDesc.Count != 1U) {
        throw std::invalid_argument("Readback requires a non-array 2D texture with one sample per pixel.");
    }
    bool const block_compressed = (desc.Format >= DXGI_FORMAT_BC1_TYPELESS && desc.Format <= DXGI_FORMAT_BC5_SNORM) ||
                                  (desc.Format >= DXGI_FORMAT_BC6H_TYPELESS && desc.Format <= DXGI_FORMAT_BC7_UNORM_SRGB);
    if (block_compressed) {
        throw std::invalid_argument("Readback requires an uncompressed 2D texture.");
    }
    D3D12_FEATURE_DATA_FORMAT_INFO format_info{.Format = desc.Format, .PlaneCount = 0U};
    check(check_feature_support(D3D12_FEATURE_FORMAT_INFO, &format_info, d3d_uint<sizeof(format_info)>()),
          "Read texture format plane count");
    if (static_cast<UINT>(format_info.PlaneCount) != 1U) {
        throw std::invalid_argument("Readback requires a single-plane 2D texture.");
    }
    TextureReadback readback;
    device_->GetCopyableFootprints(&desc, 0U, 1U, 0U, &readback.footprint_, &readback.rows_, &readback.row_bytes_, &readback.bytes_);
    if (readback.rows_ != desc.Height || readback.row_bytes_ == 0U || readback.bytes_ == UINT64_MAX) {
        throw std::invalid_argument("Readback requires an uncompressed 2D texture.");
    }
    readback.buffer_ = create_buffer(native(), readback.bytes_, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                     L"Texture readback", graphics::MemorySubsystem::Readback);
    ID3D12Resource* const references[]{&image, readback.buffer_.Get()};
    retain_upload_targets(references);
    bool const transition_needed = (current_state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0;
    if (transition_needed) {
        transition(list, image, current_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    D3D12_TEXTURE_COPY_LOCATION const source{
        .pResource = &image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0U};
    D3D12_TEXTURE_COPY_LOCATION const target{
        .pResource = readback.buffer_.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = readback.footprint_};
    list.CopyTextureRegion(&target, 0U, 0U, 0U, &source, nullptr);
    if (transition_needed) {
        transition(list, image, D3D12_RESOURCE_STATE_COPY_SOURCE, current_state);
    }
    return readback;
}

std::vector<std::uint8_t> TextureReadback::pixels() const {
    std::vector<std::uint8_t> pixels(row_bytes_ * rows_);
    void*                     mapped = nullptr;
    D3D12_RANGE const         range{.Begin = 0U, .End = bytes_};
    check(buffer_->Map(0U, &range, &mapped), "Map frame readback");
    auto const* source_bytes = static_cast<std::uint8_t const*>(mapped) + footprint_.Offset;
    for (unsigned row = 0U; row < rows_; ++row) {
        auto const* source_row = source_bytes + static_cast<std::size_t>(footprint_.Footprint.RowPitch) * row;
        static_cast<void>(std::ranges::copy(std::span(source_row, row_bytes_), pixels.data() + row_bytes_ * row));
    }
    constexpr D3D12_RANGE no_write{.Begin = 0U, .End = 0U};
    buffer_->Unmap(0U, &no_write);
    return pixels;
}

} // namespace tajs::graphics
