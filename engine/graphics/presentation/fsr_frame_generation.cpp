#include "engine/graphics/presentation/fsr_frame_generation.h"

#include "engine/core/log.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/gpu_markers.h"
#include "engine/graphics/shaders/fsr_api.h"
#include "thirdparty/amd-fsr-api/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"

#include <amd-fsr-api/framegeneration/include/ffx_framegeneration.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <optional>
#include <utility>

namespace tajs::graphics {
namespace {
std::optional<FfxApiResourceState> resource_state(D3D12_RESOURCE_STATES state) {
    if (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        return FFX_API_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    if (state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        return FFX_API_RESOURCE_STATE_COMPUTE_READ;
    }
    if (state == (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)) {
        return FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;
    }
    return std::nullopt;
}

bool matches_texture(ID3D12Resource* resource, unsigned width, unsigned height) {
    if (!resource) {
        return false;
    }
    auto const description = resource->GetDesc();
    return description.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && description.Width == width && description.Height == height &&
           description.DepthOrArraySize == 1 && description.SampleDesc.Count == 1;
}

bool same_rect(RECT first, RECT second) {
    return first.left == second.left && first.top == second.top && first.right == second.right && first.bottom == second.bottom;
}
} // namespace

struct FsrFrameGeneration::Impl {
    ID3D12Device&                           device;
    FsrApi const&                           api = FsrApi::instance();
    Microsoft::WRL::ComPtr<IDXGISwapChain4> swap_chain;
    ffxContext                              swap_context = nullptr;
    ffxContext                              effect_context = nullptr;
    // Present invokes the generation callback synchronously; the callback runs
    // under this lock. Internal presentation threads never touch effect_context.
    mutable std::mutex           mutex;
    std::atomic<std::uint64_t>   generated_frames = 0;
    std::atomic<ffxReturnCode_t> callback_error = FFX_API_RETURN_OK;
    std::string                  error;
    std::string                  provider;
    std::uint64_t                frame_id = 0;
    std::uint64_t                prepared_id = 0;
    std::uint64_t                previous_prepared_id = 0;
    std::uint64_t                diagnostic_id = diagnostics::next_id();
    std::uint64_t                source_scene_image = 0;
    std::uint64_t                previous_scene_image = 0;
    std::uint64_t                source_renderer = 0;
    std::uint64_t                source_view = 0;
    std::uint64_t                source_host = 0;
    RECT                         previous_rect{};
    DXGI_FORMAT                  format = DXGI_FORMAT_UNKNOWN;
    bool                         active = false;
    bool                         ui_registered = false;
    bool                         reported_generation = false;

    struct Configuration {
        unsigned      width, height, render_width, render_height;
        std::uint32_t flags;
        bool operator==(Configuration const&) const = default;
    };
    std::optional<Configuration> configuration;
    std::optional<Configuration> rejected_configuration;

    explicit Impl(ID3D12Device& native) : device(native) {}

    bool fail(char const* operation, ffxReturnCode_t result) {
        auto next = std::format("{} failed (AMD FSR code {}).", operation, result);
        if (next != error) {
            core::log(core::LogLevel::Warning, "fsr", next);
        }
        error = std::move(next);
        auto event =
            diagnostics::make_event(diagnostics::EventKind::Diagnostic, diagnostics::Category::Present, "FSR.FrameGeneration.Error", error);
        event.related_id = diagnostic_id;
        event.status = diagnostics::Status::Error;
        event.payload[0] = static_cast<std::uint64_t>(result);
        static_cast<void>(diagnostics::record(event));
        return false;
    }

    static ffxReturnCode_t generate(ffxDispatchDescFrameGeneration* input, void* context) noexcept {
        TAJS_PROFILE_SCOPE_CATEGORY("FSR.FrameGeneration.Callback", diagnostics::Category::Render);
        auto& self = *static_cast<Impl*>(context);
        if (!input || !self.effect_context) {
            return FFX_API_RETURN_ERROR_PARAMETER;
        }
        // The application serializes Present and Prepare; taking the same mutex
        // here would deadlock the synchronous proxy callback.
        ffxCreateBackendDX12Desc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        backend.device = &self.device;
        auto parameters = *input;
        backend.header.pNext = parameters.header.pNext;
        parameters.header.pNext = &backend.header;
        auto const result = self.api.dispatch(&self.effect_context, &parameters.header);
        input->numGeneratedFrames = parameters.numGeneratedFrames;
        if (result == FFX_API_RETURN_OK) {
            self.generated_frames.fetch_add(parameters.numGeneratedFrames, std::memory_order_relaxed);
        } else {
            // A failed dispatch must never cause the proxy to present an
            // uninitialized interpolation output.
            input->numGeneratedFrames = 0;
            self.callback_error.store(result, std::memory_order_relaxed);
        }
        auto event =
            diagnostics::make_event(diagnostics::EventKind::Counter, diagnostics::Category::Present, "FSR.Generation.RecordedOutputs",
                                    "Successful SDK recording outputs; GPU completion and display classification are not observed here");
        event.frame_id = self.source_scene_image;
        event.related_id = self.diagnostic_id;
        event.parent_id = self.source_host;
        event.payload = {self.prepared_id, self.previous_scene_image, self.source_renderer, self.source_view};
        event.value = result == FFX_API_RETURN_OK ? parameters.numGeneratedFrames : 0;
        event.status = result == FFX_API_RETURN_OK ? diagnostics::Status::Valid : diagnostics::Status::Error;
        diagnostics::set_unit(event, "recorded_outputs");
        static_cast<void>(diagnostics::record(event));
        return result;
    }

    void unregister_ui() {
        if (!swap_context || !ui_registered) {
            return;
        }
        ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 ui{};
        ui.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12;
        auto const result = api.configure(&swap_context, &ui.header);
        if (result != FFX_API_RETURN_OK) {
            fail("Clear FSR UI composition", result);
        }
        ui_registered = false;
    }

    void wait() {
        if (!swap_context || FAILED(device.GetDeviceRemovedReason())) {
            return;
        }
        TAJS_PROFILE_WAIT("FSR.Proxy.WaitForPresents");
        ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 description{};
        description.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
        auto const result = api.dispatch(&swap_context, &description.header);
        if (result != FFX_API_RETURN_OK) {
            fail("Retire FSR presentation", result);
        }
    }

    void stop() {
        if (!active && !ui_registered && prepared_id == 0 && previous_prepared_id == 0) {
            return;
        }
        TAJS_PROFILE_SCOPE_CATEGORY("FSR.FrameGeneration.Disable", diagnostics::Category::Present);
        // Disabling generation flushes previous interpolation/composition work
        // before the effect context or its inputs can be released.
        if (effect_context && active && SUCCEEDED(device.GetDeviceRemovedReason())) {
            ffxConfigureDescFrameGeneration description{};
            description.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
            description.swapChain = swap_chain.Get();
            description.frameID = frame_id + 1;
            auto const result = api.configure(&effect_context, &description.header);
            if (result != FFX_API_RETURN_OK) {
                fail("Disable FSR frame generation", result);
            }
        }
        unregister_ui();
        active = false;
        prepared_id = previous_prepared_id = 0;
    }

    void release_effect() {
        TAJS_PROFILE_SCOPE_CATEGORY("FSR.FrameGeneration.ReleaseContext", diagnostics::Category::Present);
        stop();
        wait();
        if (effect_context) {
            auto const result = api.destroy(&effect_context, nullptr);
            effect_context = nullptr;
            if (result != FFX_API_RETURN_OK) {
                fail("Destroy FSR frame-generation context", result);
            }
        }
        configuration.reset();
    }

    bool ensure_effect(FrameGenerationInput const& input, unsigned width, unsigned height) {
        std::uint32_t flags = 0;
        if (input.depth_inverted) {
            flags |= FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
        }
        if (input.depth_infinite) {
            flags |= FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE;
        }
        if (input.motion_vectors_jittered) {
            flags |= FFX_FRAMEGENERATION_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION;
        }
        Configuration const next{width, height, std::max(input.render_width, input.display_width),
                                 std::max(input.render_height, input.display_height), flags};
        if (effect_context && configuration == next) {
            return true;
        }
        if (rejected_configuration == next) {
            return false;
        }
        TAJS_PROFILE_SCOPE_CATEGORY("FSR.FrameGeneration.CreateContext", diagnostics::Category::Present);
        release_effect();
        ffxCreateBackendDX12Desc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        backend.device = &device;
        ffxCreateContextDescFrameGenerationVersion version{};
        version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
        version.header.pNext = &backend.header;
        version.version = FFX_FRAMEGENERATION_VERSION;
        ffxCreateContextDescFrameGeneration description{};
        description.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
        description.header.pNext = &version.header;
        description.flags = flags;
        description.displaySize = {width, height};
        description.maxRenderSize = {next.render_width, next.render_height};
        description.backBufferFormat = ffxApiGetSurfaceFormatDX12(format);
        auto const result = api.create(&effect_context, &description.header, nullptr);
        if (result != FFX_API_RETURN_OK) {
            if (effect_context) {
                api.destroy(&effect_context, nullptr);
                effect_context = nullptr;
            }
            rejected_configuration = next;
            return fail("Create FSR frame-generation context", result);
        }
        rejected_configuration.reset();
        configuration = next;
        provider = api.provider(effect_context);
        error.clear();
        callback_error.store(FFX_API_RETURN_OK, std::memory_order_relaxed);
        core::log_format(core::LogLevel::Info, "fsr", "Frame generation provider: {}.", provider);
        return true;
    }

    ~Impl() {
        std::lock_guard lock(mutex);
        release_effect();
        if (swap_context) {
            api.destroy(&swap_context, nullptr);
            swap_context = nullptr;
        }
        swap_chain.Reset();
    }
};

FsrFrameGeneration::FsrFrameGeneration(ID3D12Device& device) : impl_(std::make_unique<Impl>(device)) {}
FsrFrameGeneration::~FsrFrameGeneration() = default;

bool FsrFrameGeneration::create_swap_chain(IDXGIFactory2& factory, ID3D12CommandQueue& queue, HWND window,
                                           DXGI_SWAP_CHAIN_DESC1& description, Microsoft::WRL::ComPtr<IDXGISwapChain3>& output) {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.Proxy.CreateSwapChain", diagnostics::Category::Startup);
    auto&           state = *impl_;
    std::lock_guard lock(state.mutex);
    if (!state.api.available()) {
        state.error = state.api.error();
        return false;
    }
    if (state.swap_context) {
        state.error = "The FSR presentation surface already exists.";
        return false;
    }
    ffxCreateContextDescFrameGenerationSwapChainVersionDX12 version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
    version.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
    ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
    create.header.pNext = &version.header;
    create.swapchain = state.swap_chain.ReleaseAndGetAddressOf();
    create.hwnd = window;
    create.desc = &description;
    create.dxgiFactory = &factory;
    create.gameQueue = &queue;
    auto const result = state.api.create(&state.swap_context, &create.header, nullptr);
    if (result != FFX_API_RETURN_OK) {
        if (state.swap_context) {
            state.api.destroy(&state.swap_context, nullptr);
            state.swap_context = nullptr;
        }
        state.swap_chain.Reset();
        return state.fail("Create FSR presentation swap chain", result);
    }
    if (!state.swap_chain || FAILED(state.swap_chain.As(&output))) {
        state.api.destroy(&state.swap_context, nullptr);
        state.swap_context = nullptr;
        state.swap_chain.Reset();
        state.error = "The FSR proxy did not expose IDXGISwapChain3.";
        return false;
    }
    state.format = description.Format;
    state.error.clear();
    return true;
}

bool FsrFrameGeneration::prepare(ID3D12GraphicsCommandList& commands, FrameGenerationInput const& input, RECT rect, unsigned window_width,
                                 unsigned window_height) {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.FrameGeneration.Prepare", diagnostics::Category::Render);
    auto&           state = *impl_;
    std::lock_guard lock(state.mutex);
    if (!state.swap_context) {
        return false;
    }
    auto const depth_state = resource_state(input.depth_state), motion_state = resource_state(input.motion_state);
    auto const finite_vector = [](std::array<float, 3> const& value) {
        return std::ranges::all_of(value, [](float item) { return std::isfinite(item); });
    };
    auto const direction = [&](std::array<float, 3> const& value) {
        float const length = value[0] * value[0] + value[1] * value[1] + value[2] * value[2];
        return finite_vector(value) && std::abs(length - 1.F) < .01F;
    };
    if (input.display_width < 64 || input.display_height < 64 || input.render_width < 32 || input.render_height < 32 || rect.left < 0 ||
        rect.top < 0 || rect.right > static_cast<LONG>(window_width) || rect.bottom > static_cast<LONG>(window_height) ||
        rect.right - rect.left != static_cast<LONG>(input.display_width) ||
        rect.bottom - rect.top != static_cast<LONG>(input.display_height) || !depth_state || !motion_state ||
        !matches_texture(input.depth, input.render_width, input.render_height) ||
        !matches_texture(input.motion, input.render_width, input.render_height) || !std::isfinite(input.jitter_x) ||
        !std::isfinite(input.jitter_y) || !std::isfinite(input.frame_time_ms) || input.frame_time_ms <= 0 ||
        !std::isfinite(input.camera_near) || input.camera_near <= 0 ||
        (!input.depth_infinite && (!std::isfinite(input.camera_far) || input.camera_far <= input.camera_near)) ||
        !std::isfinite(input.camera_fov_y) || input.camera_fov_y <= 0 || input.camera_fov_y >= 3.14159265F ||
        !finite_vector(input.camera_position) || !direction(input.camera_up) || !direction(input.camera_right) ||
        !direction(input.camera_forward)) {
        state.stop();
        state.error = "Frame generation needs a perspective scene with matching depth, motion and viewport extents.";
        return false;
    }
    if (auto const result = state.callback_error.load(std::memory_order_relaxed); result != FFX_API_RETURN_OK) {
        state.stop();
        return state.fail("Dispatch FSR interpolation", result);
    }
    if (!state.ensure_effect(input, window_width, window_height)) {
        return false;
    }
    auto const                      frame_id = state.frame_id + 1;
    GpuEventScope                   marker(commands, "FSR.FrameGeneration.Prepare", input.scene_image_id);
    ffxConfigureDescFrameGeneration configure{};
    configure.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    configure.swapChain = state.swap_chain.Get();
    configure.frameGenerationEnabled = true;
    configure.allowAsyncWorkloads = false;
    configure.frameGenerationCallback = Impl::generate;
    configure.frameGenerationCallbackUserContext = &state;
    configure.generationRect = {rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top};
    configure.frameID = frame_id;
    auto result = state.api.configure(&state.effect_context, &configure.header);
    if (result != FFX_API_RETURN_OK) {
        state.stop();
        return state.fail("Configure FSR frame generation", result);
    }
    // Mark the configured context active before prepare, so a preparation error
    // disables the proxy callback instead of leaving partially prepared work.
    state.active = true;
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = &state.device;
    ffxDispatchDescFrameGenerationPrepareV2 prepare{};
    prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prepare.header.pNext = &backend.header;
    prepare.frameID = frame_id;
    prepare.commandList = &commands;
    prepare.renderSize = {input.render_width, input.render_height};
    prepare.jitterOffset = {input.jitter_x, input.jitter_y};
    prepare.motionVectorScale = {static_cast<float>(input.render_width), static_cast<float>(input.render_height)};
    prepare.frameTimeDelta = input.frame_time_ms;
    prepare.reset = input.reset || state.previous_prepared_id + 1 != frame_id || state.previous_prepared_id == 0 ||
                    !same_rect(rect, state.previous_rect) || input.frame_time_ms > 100.F;
    prepare.cameraNear = input.camera_near;
    prepare.cameraFar = input.camera_far;
    prepare.cameraFovAngleVertical = input.camera_fov_y;
    prepare.viewSpaceToMetersFactor = 1.F;
    prepare.depth = ffxApiGetResourceDX12(input.depth, *depth_state);
    prepare.motionVectors = ffxApiGetResourceDX12(input.motion, *motion_state);
    std::ranges::copy(input.camera_position, prepare.cameraPosition);
    std::ranges::copy(input.camera_up, prepare.cameraUp);
    std::ranges::copy(input.camera_right, prepare.cameraRight);
    std::ranges::copy(input.camera_forward, prepare.cameraForward);
    result = state.api.dispatch(&state.effect_context, &prepare.header);
    if (result != FFX_API_RETURN_OK) {
        state.stop();
        return state.fail("Prepare FSR frame generation", result);
    }
    state.prepared_id = state.previous_prepared_id = frame_id;
    state.previous_scene_image = prepare.reset ? 0 : state.source_scene_image;
    state.source_scene_image = input.scene_image_id;
    state.source_renderer = input.renderer_id;
    state.source_view = input.view_id;
    state.source_host = input.host_id;
    state.previous_rect = rect;
    state.error.clear();
    return true;
}

bool FsrFrameGeneration::register_ui(ID3D12Resource& resource) {
    auto&           state = *impl_;
    std::lock_guard lock(state.mutex);
    if (!state.swap_context || !state.active) {
        return false;
    }
    ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 ui{};
    ui.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12;
    ui.uiResource = ffxApiGetResourceDX12(&resource, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    ui.flags = FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_USE_PREMUL_ALPHA |
               FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_ENABLE_INTERNAL_UI_DOUBLE_BUFFERING;
    auto const result = state.api.configure(&state.swap_context, &ui.header);
    if (result != FFX_API_RETURN_OK) {
        state.stop();
        return state.fail("Register FSR UI composition", result);
    }
    state.ui_registered = true;
    return true;
}

void FsrFrameGeneration::disable() {
    std::lock_guard lock(impl_->mutex);
    impl_->stop();
}
void FsrFrameGeneration::reset_for_resize() {
    std::lock_guard lock(impl_->mutex);
    impl_->release_effect();
    impl_->callback_error.store(FFX_API_RETURN_OK, std::memory_order_relaxed);
    impl_->rejected_configuration.reset();
}
void FsrFrameGeneration::wait_for_presents() {
    std::lock_guard lock(impl_->mutex);
    impl_->wait();
}

HRESULT FsrFrameGeneration::present(UINT interval, UINT flags) {
    TAJS_PROFILE_SCOPE_CATEGORY("FSR.Proxy.Present", diagnostics::Category::Present);
    auto&           state = *impl_;
    std::lock_guard lock(state.mutex);
    if (!state.swap_chain) {
        return E_UNEXPECTED;
    }
    if (state.active && state.prepared_id != state.frame_id + 1) {
        state.stop();
    }
    auto const result = state.swap_chain->Present(interval, flags);
    if (SUCCEEDED(result) && !state.reported_generation && state.generated_frames.load(std::memory_order_relaxed) != 0) {
        core::log(core::LogLevel::Info, "fsr", "The FSR proxy recorded its first interpolation output; display timing is unobserved.");
        state.reported_generation = true;
    }
    ++state.frame_id;
    state.prepared_id = 0;
    return result;
}

FrameGenerationStatus FsrFrameGeneration::status() const {
    auto const&     state = *impl_;
    std::lock_guard lock(state.mutex);
    return {.available = state.swap_context != nullptr,
            .active = state.active,
            .generated_frames = state.generated_frames.load(std::memory_order_relaxed),
            .provider = state.provider,
            .message = state.error};
}
} // namespace tajs::graphics
