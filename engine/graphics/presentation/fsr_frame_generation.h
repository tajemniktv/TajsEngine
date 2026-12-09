#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace tajs::graphics {
// The scene occupies generationRect in the window-sized backbuffer. Depth and
// motion start at (0,0), cover render_size and map to the complete display_size
// viewport. Motion is previousUV-currentUV; the SDK converts it to pixel space.
// Resources remain owned by the renderer and are read on the application's
// direct queue. The SDK restores the declared resource states after prepare.
struct FrameGenerationInput {
    std::uint64_t         scene_image_id = 0;
    std::uint64_t         renderer_id = 0;
    std::uint64_t         view_id = 0;
    std::uint64_t         host_id = 0;
    ID3D12Resource*       depth = nullptr;
    ID3D12Resource*       motion = nullptr;
    D3D12_RESOURCE_STATES depth_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES motion_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    unsigned              render_width = 0;
    unsigned              render_height = 0;
    unsigned              display_width = 0;
    unsigned              display_height = 0;
    float                 jitter_x = 0;
    float                 jitter_y = 0;
    float                 frame_time_ms = 16.667F;
    float                 camera_near = .1F;
    float                 camera_far = 1000.F;
    float                 camera_fov_y = 1.2F;
    std::array<float, 3>  camera_position{};
    std::array<float, 3>  camera_up{0, 1, 0};
    std::array<float, 3>  camera_right{1, 0, 0};
    std::array<float, 3>  camera_forward{0, 0, 1};
    bool                  depth_inverted = false;
    bool                  depth_infinite = false;
    bool                  motion_vectors_jittered = true;
    bool                  reset = false;
};

struct FrameGenerationStatus {
    bool          available = false;
    bool          active = false;
    std::uint64_t generated_frames = 0; // Successful SDK callback outputs; not observed displayed frames.
    std::string   provider;
    std::string   message;
};

// Owns the signed SDK proxy/context and its asynchronous presentation lifetime.
// All public operations run on the host's render thread. The callback only
// records interpolation work; the proxy owns interpolation and present pacing.
class FsrFrameGeneration {
public:
    explicit FsrFrameGeneration(ID3D12Device& device);
    ~FsrFrameGeneration();
    FsrFrameGeneration(FsrFrameGeneration const&) = delete;
    FsrFrameGeneration& operator=(FsrFrameGeneration const&) = delete;

    bool create_swap_chain(IDXGIFactory2& factory, ID3D12CommandQueue& queue, HWND window, DXGI_SWAP_CHAIN_DESC1& description,
                           Microsoft::WRL::ComPtr<IDXGISwapChain3>& output);
    bool prepare(ID3D12GraphicsCommandList& commands, FrameGenerationInput const& input, RECT generation_rect, unsigned window_width,
                 unsigned window_height);
    bool register_ui(ID3D12Resource& resource);
    void disable();
    void reset_for_resize();
    void wait_for_presents();
    HRESULT present(UINT interval, UINT flags);
    FrameGenerationStatus status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::graphics
