#include "engine/graphics/presentation/swap_chain.h"

#include "engine/core/log.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <utility>

namespace tajs::graphics {
SwapChain::SwapChain(ID3D12Device& device, IDXGIFactory2& factory, ID3D12CommandQueue& queue, HWND window, DXGI_FORMAT const format)
    : device_(device), format_(format), rtvs_(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, static_cast<unsigned>(buffers_.size()) + 1U),
      frame_generation_(std::make_unique<FsrFrameGeneration>(device)) {
    TAJS_PROFILE_SCOPE_CATEGORY("SwapChain.Create", diagnostics::Category::Startup);
    Microsoft::WRL::ComPtr<IDXGIFactory5> presentation;
    BOOL                                  tearing = FALSE;
    if (SUCCEEDED(factory.QueryInterface(IID_PPV_ARGS(&presentation))) &&
        SUCCEEDED(presentation->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, d3d_uint<sizeof(tearing)>())) &&
        tearing != FALSE) {
        flags_ = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
    constexpr UINT        waitable = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    DXGI_SWAP_CHAIN_DESC1 desc{.Width = 0U,
                               .Height = 0U,
                               .Format = format_,
                               .Stereo = FALSE,
                               .SampleDesc = {.Count = 1U, .Quality = 0U},
                               .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
                               .BufferCount = static_cast<UINT>(buffers_.size()),
                               .Scaling = DXGI_SCALING_STRETCH,
                               .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
                               .AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED,
                               .Flags = flags_};
    // The SDK proxy needs explicit dimensions; DXGI's zero-size HWND inference
    // happens too late for its replacement buffers and pacing resources.
    RECT client{};
    check(GetClientRect(window, &client) ? S_OK : HRESULT_FROM_WIN32(GetLastError()), "Read presentation window dimensions");
    desc.Width = static_cast<UINT>(std::max(1L, client.right - client.left));
    desc.Height = static_cast<UINT>(std::max(1L, client.bottom - client.top));
    // The FSR proxy's waitable-object tracker can spin a core per HWND
    // even when idle. Let its Present pace the render owner. Request the
    // latency event only for a native DXGI swap chain.
    proxy_presentation_ = frame_generation_->create_swap_chain(factory, queue, window, desc, swap_chain_);
    if (!proxy_presentation_) {
        desc.Flags = flags_ | waitable;
    }
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;
    HRESULT result = proxy_presentation_ ? S_OK : factory.CreateSwapChainForHwnd(&queue, window, &desc, nullptr, nullptr, &swap_chain);
    if (result == DXGI_ERROR_UNSUPPORTED || result == DXGI_ERROR_INVALID_CALL || result == E_INVALIDARG) {
        HRESULT const waitable_error = result;
        desc.Flags = flags_;
        result = factory.CreateSwapChainForHwnd(&queue, window, &desc, nullptr, nullptr, swap_chain.ReleaseAndGetAddressOf());
        if (SUCCEEDED(result)) {
            core::log_format(core::LogLevel::Warning, "d3d12", "Waitable presentation unavailable (HRESULT 0x{:08X}).",
                             static_cast<unsigned>(waitable_error));
        }
    }
    check(result, "Create window swap chain");
    flags_ = desc.Flags;
    check(factory.MakeWindowAssociation(window, d3d_uint<DXGI_MWA_NO_ALT_ENTER>()), "Set window association");
    if (!proxy_presentation_) {
        check(swap_chain.As(&swap_chain_), "Get the swap chain interface");
    }
    if ((flags_ & waitable) != 0U) {
        check(swap_chain_->SetMaximumFrameLatency(1U), "Limit the presentation queue");
        frame_ready_event_.reset(swap_chain_->GetFrameLatencyWaitableObject());
        if (frame_ready_event_ == nullptr) {
            check(E_HANDLE, "Get the swap chain frame-ready event");
        }
    }
    check(swap_chain_->GetDesc1(&desc), "Get swap chain dimensions");
    acquire_buffers(desc.Width, desc.Height);
}

SwapChain::~SwapChain() {
    // The device's direct-queue fence does not retire the proxy's presentation
    // queues. Retire those before releasing UI targets or replacement buffers.
    frame_generation_->reset_for_resize();
    frame_generation_ui_.Reset();
    buffers_ = {};
    frame_ready_event_.reset();
    swap_chain_.Reset();
    frame_generation_.reset();
}

void SwapChain::resize(unsigned const width, unsigned const height) {
    TAJS_PROFILE_SCOPE_CATEGORY("SwapChain.Resize", diagnostics::Category::Render);
    if (!needs_resize(width, height)) {
        return;
    }
    // The Device retires its own submission; the proxy has additional queues.
    frame_generation_->reset_for_resize();
    frame_generation_ui_.Reset();
    ui_recording_ = false;
    buffers_ = {};
    width_ = 0U;
    height_ = 0U;
    check(swap_chain_->ResizeBuffers(static_cast<UINT>(buffers_.size()), width, height, format_, flags_), "Resize swap chain");
    acquire_buffers(width, height);
    ++generation_;
}

bool SwapChain::needs_resize(unsigned const width, unsigned const height) const {
    return width != 0U && height != 0U && (width != width_ || height != height_);
}

HRESULT SwapChain::present(bool const vsync, SubmissionSnapshot const& submission) {
    if (ui_recording_) {
        throw std::logic_error("End frame-generation UI composition before presenting.");
    }
    constexpr UINT allow_tearing = static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
    UINT const     flags = !vsync && (flags_ & allow_tearing) != 0U ? DXGI_PRESENT_ALLOW_TEARING : 0U;
    TAJS_PROFILE_SCOPE_CATEGORY("SwapChain.Present", diagnostics::Category::Present);
    last_present_ = {.id = diagnostics::next_id(),
                     .swapchain_id = diagnostics_id_,
                     .swapchain_generation = generation_,
                     .recording_id = submission.recording_id,
                     .submission_id = submission.submission_id,
                     .begin = diagnostics::now(),
                     .proxy = proxy_presentation_,
                     .vsync = vsync};
    auto const result =
        proxy_presentation_ ? frame_generation_->present(vsync ? 1U : 0U, flags) : swap_chain_->Present(vsync ? 1U : 0U, flags);
    last_present_.end = diagnostics::now();
    last_present_.result = result;
    auto event = diagnostics::make_event(diagnostics::EventKind::Presentation, diagnostics::Category::Present,
                                         proxy_presentation_ ? "Present.FsrProxy.Call" : "Present.Dxgi.Call",
                                         "CPU API entry/return; display time is not observed");
    event.id = last_present_.id;
    event.related_id = submission.submission_id;
    event.begin = last_present_.begin;
    event.end = last_present_.end;
    event.value = diagnostics::milliseconds(event.begin, event.end);
    event.status = SUCCEEDED(result) ? diagnostics::Status::Valid : diagnostics::Status::Error;
    event.payload = {diagnostics_id_, generation_, submission.recording_id, static_cast<std::uint64_t>(static_cast<std::uint32_t>(result))};
    diagnostics::set_detail(event, std::format("CPU API entry/return; vsync={}; proxy={}; flags={}; display time is not observed", vsync,
                                               proxy_presentation_, flags));
    diagnostics::set_unit(event, "ms");
    static_cast<void>(diagnostics::record(event));
    return result;
}

bool SwapChain::prepare_frame_generation(ID3D12GraphicsCommandList& commands, FrameGenerationInput const& input, RECT viewport) {
    return frame_generation_->prepare(commands, input, viewport, width_, height_);
}

D3D12_CPU_DESCRIPTOR_HANDLE SwapChain::begin_frame_generation_ui(ID3D12GraphicsCommandList& commands) {
    if (ui_recording_ || !frame_generation_->status().active) {
        throw std::logic_error("Prepare frame generation before beginning its UI composition.");
    }
    constexpr auto readable = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    auto const     rtv = rtvs_.cpu(static_cast<unsigned>(buffers_.size()));
    if (!frame_generation_ui_) {
        D3D12_CLEAR_VALUE const clear{.Format = format_, .Color = {0, 0, 0, 0}};
        frame_generation_ui_ = create_texture_2d(device_, width_, height_, format_, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, readable,
                                                 &clear, L"FSR editor UI", graphics::MemorySubsystem::Presentation);
        device_.CreateRenderTargetView(frame_generation_ui_.Get(), nullptr, rtv);
    }
    Device::transition(commands, *frame_generation_ui_.Get(), readable, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ui_recording_ = true;
    return rtv;
}

bool SwapChain::end_frame_generation_ui(ID3D12GraphicsCommandList& commands) {
    if (!ui_recording_) {
        throw std::logic_error("No frame-generation UI composition is open.");
    }
    constexpr auto readable = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Device::transition(commands, *frame_generation_ui_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, readable);
    ui_recording_ = false;
    return frame_generation_->register_ui(*frame_generation_ui_.Get());
}

void SwapChain::disable_frame_generation() { frame_generation_->disable(); }
void SwapChain::wait_for_presents() { frame_generation_->wait_for_presents(); }
FrameGenerationStatus SwapChain::frame_generation_status() const { return frame_generation_->status(); }

ID3D12Resource& SwapChain::back_buffer() const {
    auto const& buffer = buffers_[swap_chain_->GetCurrentBackBufferIndex()];
    if (buffer == nullptr) {
        throw std::logic_error("The swap chain has no acquired back buffer.");
    }
    return *buffer.Get();
}

D3D12_CPU_DESCRIPTOR_HANDLE SwapChain::back_buffer_rtv() const { return rtvs_.cpu(swap_chain_->GetCurrentBackBufferIndex()); }

void SwapChain::acquire_buffers(unsigned const width, unsigned const height) {
    decltype(buffers_) acquired;
    for (unsigned index = 0U; index < acquired.size(); ++index) {
        check(swap_chain_->GetBuffer(index, IID_PPV_ARGS(&acquired[index])), "Get swap chain buffer");
        device_.CreateRenderTargetView(acquired[index].Get(), nullptr, rtvs_.cpu(index));
    }
    buffers_ = std::move(acquired);
    width_ = width;
    height_ = height;
}
} // namespace tajs::graphics
