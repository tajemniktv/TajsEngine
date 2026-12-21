#pragma once

#include "engine/graphics/commands/command_queue.h"
#include "engine/graphics/commands/copy_queue.h"
#include "engine/graphics/presentation/swap_chain.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace tajs::graphics {
void check(HRESULT result, char const* operation);

// Trigger lazy GPU validation patching without touching the presentation queue.
void warm_validation_pipeline(ID3D12Device& device, ID3D12PipelineState& pipeline);

template <std::size_t Value> consteval UINT d3d_uint() {
    static_assert(Value <= std::numeric_limits<UINT>::max());
    return static_cast<UINT>(Value);
}

struct UploadStagingStats {
    std::uint64_t copy_submissions = 0, copy_bytes = 0, copy_fallbacks = 0;
    std::uint64_t staged_bytes = 0;
    std::uint64_t reusable_capacity_bytes = 0;
    std::uint64_t reusable_allocations = 0;
    std::uint64_t reuses = 0;
    std::uint64_t transient_allocations = 0;
    std::size_t   deferred_resources = 0;
};

class TextureReadback {
public:
    // Read only after the recording's submission has completed.
    [[nodiscard]] std::vector<std::uint8_t> pixels() const;

private:
    friend class Device;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer_;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT     footprint_{};
    UINT64                                 bytes_ = 0, row_bytes_ = 0;
    unsigned                               rows_ = 0;
};

struct DeviceCapabilities {
    bool                                  direct_heap_indexing = false;
    bool                                  gpu_descriptor_copy = false;
    bool                                  barycentrics = false;
    bool                                  int64_atomics = false;
    bool                                  typed_uav_rgba16 = false;
    D3D12_VARIABLE_SHADING_RATE_TIER      variable_shading_rate = D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED;
    D3D12_CONSERVATIVE_RASTERIZATION_TIER conservative_rasterization = D3D12_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
    D3D12_TILED_RESOURCES_TIER            tiled_resources = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
    D3D12_SAMPLER_FEEDBACK_TIER           sampler_feedback = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;

    D3D_SHADER_MODEL            shader_model = D3D_SHADER_MODEL_6_0;
    D3D12_RESOURCE_BINDING_TIER resource_binding = D3D12_RESOURCE_BINDING_TIER_1;
    D3D12_RAYTRACING_TIER       raytracing = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    D3D12_MESH_SHADER_TIER      mesh_shaders = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
    bool                        wave_operations = false;
    bool                        native_16bit_operations = false;
    bool                        enhanced_barriers = false;
    bool                        copy_timestamps = false;
    unsigned                    wave_lane_minimum = 0;
    unsigned                    wave_lane_maximum = 0;
};

// Explicit modes require the debug layer and check all reported warnings/errors.
// Default retains the build preset's existing diagnostic behavior.
enum class ValidationMode { Default, Api, Gpu };

class Device {
public:
    static constexpr DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;

    explicit Device(bool validation);
    explicit Device(ValidationMode validation);
    ~Device();
    Device(Device const&) = delete;
    Device& operator=(Device const&) = delete;

    ID3D12Device& native() const { return *device_.Get(); }
    HRESULT check_feature_support(D3D12_FEATURE feature, void* data, UINT size) const;
    DeviceCapabilities const& capabilities() const { return capabilities_; }
    DeviceDiagnosticsStatus const& diagnostics_status() const { return diagnostics_status_; }
    std::uint64_t timestamp_frequency() const;
    std::optional<VideoMemoryBudget> video_memory_budget(DXGI_MEMORY_SEGMENT_GROUP segment = DXGI_MEMORY_SEGMENT_GROUP_LOCAL) const;
    [[nodiscard]] GpuMemorySnapshot gpu_memory_snapshot() const;
    // A zero growth ceiling still permits suballocation from owned blocks.
    // Disable optional resources separately when testing fallback paths.
    void set_optional_resources_enabled(bool value) { optional_resources_enabled_ = value; }
    [[nodiscard]] bool optional_resources_enabled() const { return optional_resources_enabled_; }
    void set_optional_growth_limit(std::uint64_t bytes) { optional_growth_limit_ = bytes; }
    [[nodiscard]] std::uint64_t optional_growth_limit() const { return optional_growth_limit_; }
    // Shared with all wrappers of this native device. Applies to new ranges.
    void set_streaming_allocation_limit(std::uint64_t bytes);
    void set_residency_policy(ResidencyPolicy const& policy);
    ID3D12GraphicsCommandList& begin();
    // Checks the direct queue slot fence without waiting. The host owns DXGI presentation pacing.
    ID3D12GraphicsCommandList* try_begin_frame();
    // Queue owner only. Null means already ready. Both methods return the
    // same borrowed auto-reset wake hint, independent of synchronous waits.
    // Recheck the relevant predicate on wake. No slot reservation or retirement.
    [[nodiscard]] HANDLE frame_slot_event() { return commands_->frame_slot_event(); }
    [[nodiscard]] HANDLE submission_event(std::uint64_t submission) { return commands_->submission_event(submission); }
    ID3D12GraphicsCommandList& recording_list() const { return commands_->recording_list(); }
    void observe_recording(CommandQueue::CompletionObserver observer) { commands_->observe_recording(std::move(observer)); }
    // Keep an owner alive until this recording is canceled or its GPU work retires.
    void retain_recording_owner(std::shared_ptr<void const> owner) { commands_->retain_recording_owner(std::move(owner)); }
    SubmissionSnapshot recording_snapshot() const { return commands_->recording_snapshot(); }
    SubmissionSnapshot last_submission_snapshot() const { return commands_->last_submission_snapshot(); }
    bool is_recording() const { return commands_->is_recording(); }
    void collect_diagnostics() {
        copy_queue_.collect();
        commands_->collect_diagnostics();
    }
    void cancel_recording() {
        commands_->cancel_recording();
        back_buffer_recording_ = nullptr;
    }
    std::uint64_t diagnostics_queue_id() const { return commands_->diagnostics_id(); }
    void submit(bool wait = true);
    void submit(SwapChain& surface, bool vsync, bool wait);
    std::uint64_t last_submission() const { return commands_->last_submission(); }
    bool submission_complete(std::uint64_t const submission) const { return commands_->submission_complete(submission); }
    void wait_idle();
    void enqueue_wait(ID3D12Fence& fence, std::uint64_t value);
    unsigned command_slot() const { return commands_->slot(); }
    bool try_resize_surface(SwapChain& surface, unsigned width, unsigned height);
    std::unique_ptr<SwapChain> create_presentation_surface(HWND window);
    // Bracket composition in the active list. The host binds and clears the returned RTV.
    D3D12_CPU_DESCRIPTOR_HANDLE begin_back_buffer(SwapChain& surface);
    void end_back_buffer();
    // Copy an image matching the surface's format and dimensions from COPY_SOURCE in the active list.
    void copy_to_back_buffer(SwapChain& surface, ID3D12Resource& source);

    Microsoft::WRL::ComPtr<ID3D12Resource> upload(std::span<std::byte const> bytes) const;
    // Reserve a single upload arena for the next submission. Reuse waits only for that slot.
    Microsoft::WRL::ComPtr<ID3D12Resource> stage_upload(std::uint64_t bytes);
    void retain_upload_targets(std::span<ID3D12Resource* const> resources);
    void defer_release(std::span<ID3D12Resource* const> resources);
    UploadStagingStats upload_staging_stats() const;
    CopyQueue& copy_queue() { return copy_queue_; }
    ID3D12Fence& submission_fence() const { return commands_->native_fence(); }
    CommandQueue& mapping_queue() { return *commands_; }
    std::vector<std::uint8_t> read_rgba(ID3D12Resource& image, D3D12_RESOURCE_STATES current_state = D3D12_RESOURCE_STATE_COPY_SOURCE);
    // Returns tightly packed rows from the base mip of a single-plane uncompressed texture.
    std::vector<std::uint8_t> read_texture_2d(ID3D12Resource& image, D3D12_RESOURCE_STATES current_state);
    [[nodiscard]] TextureReadback record_texture_readback(ID3D12Resource& image, D3D12_RESOURCE_STATES current_state);

    static void transition(ID3D12GraphicsCommandList& list, ID3D12Resource& resource, D3D12_RESOURCE_STATES before,
                           D3D12_RESOURCE_STATES after, UINT subresource = UINT_MAX);
    static D3D12_BARRIER_LAYOUT texture_layout(D3D12_RESOURCE_STATES state);
    static void order_uav(ID3D12GraphicsCommandList& list, ID3D12Resource* resource, D3D12_BARRIER_SYNC scope);

private:
    void submit_to(SwapChain* surface, bool vsync, bool wait);
    void validate(bool clear);

    Microsoft::WRL::ComPtr<ID3D12Device16>                                       device_;
    DeviceCapabilities                                                           capabilities_;
    DeviceDiagnosticsStatus                                                      diagnostics_status_;
    Microsoft::WRL::ComPtr<IDXGIFactory6>                                        factory_;
    std::shared_ptr<class ResourceAllocator>                                     allocator_;
    Microsoft::WRL::ComPtr<IDXGIAdapter3>                                        adapter_;
    Microsoft::WRL::ComPtr<ID3D12InfoQueue>                                      info_;
    UINT64                                                                       validation_cursor_ = 0;
    SwapChain*                                                                   back_buffer_recording_ = nullptr;
    std::optional<CommandQueue>                                                  commands_;
    CopyQueue                                                                    copy_queue_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, CommandQueue::slot_count> staging_;
    UploadStagingStats                                                           staging_stats_;
    bool                                                                         optional_resources_enabled_ = true;
    std::uint64_t optional_growth_limit_ = std::numeric_limits<std::uint64_t>::max();
};
} // namespace tajs::graphics
