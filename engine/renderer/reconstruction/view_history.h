#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/reconstruction/path_schedule.h"
#include "engine/renderer/reconstruction/projection_jitter.h"
#include "engine/scene/document.h"

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
struct PathWave;
class ViewHistory {
public:
    ViewHistory(graphics::Device& graphics, graphics::DescriptorHeap const& rtvs, graphics::DescriptorHeap const& srvs)
        : graphics_(graphics), rtvs_(rtvs), srvs_(srvs) {}

    void resize(unsigned width, unsigned height);
    void invalidate_scene();
    void scene_changed(bool reset_temporal);
    void lighting_changed();
    DirectX::XMMATRIX begin_temporal(DirectX::XMMATRIX const& view, DirectX::XMMATRIX const& projection, scene::Camera const& camera,
                                     FrameOptions const& options);
    void begin_path(DirectX::XMFLOAT4X4 const& view_projection, scene::Camera const& camera, FrameOptions const& options,
                    bool raster_primary = false);
    [[nodiscard]] PathPhase schedule_path(FrameOptions const& options, PathPhaseTiming timing = {},
                                          FrameExecution execution = FrameExecution::Queued, std::size_t light_count = 1);
    DirectX::XMMATRIX jitter_path_projection(DirectX::XMMATRIX const& projection, bool accumulate) const;
    void finish_frame(DirectX::XMFLOAT4X4 const& view_projection, FrameOptions const& options, PathPhase const& phase, bool temporal);
    [[nodiscard]] unsigned path_samples() const { return path_.samples(); }
    [[nodiscard]] unsigned path_phase() const { return path_.phase(); }
    [[nodiscard]] bool temporal_pending() const { return temporal_settle_ != 0; }
    [[nodiscard]] unsigned temporal_frames() const { return temporal_frames_; }
    [[nodiscard]] bool temporal_valid() const { return temporal_frames_ != 0; }
    [[nodiscard]] DirectX::XMFLOAT4X4 const& previous_view() const { return temporal_previous_view_; }

    void record_path(ID3D12GraphicsCommandList& list, DirectX::XMMATRIX const& inverse_view, ID3D12PipelineState& pipeline,
                     PathPhase const& phase, PathWave const* wave, bool mesh_lights, ID3D12CommandSignature& dispatch,
                     ID3D12Resource* readback);
    void resolve_path_phase(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline) const;
    [[nodiscard]] unsigned previous_temporal_surface_srv() const;
    void record_temporal(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline) const;
    void prepare_denoise();
    void record_denoise(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline, bool accumulated) const;
    struct Image {
        unsigned        srv;
        ID3D12Resource* resource;
    };
    [[nodiscard]] Image denoised_image() const;
    [[nodiscard]] Image preview_image(bool path, bool accumulate) const;
    [[nodiscard]] ID3D12Resource* resolved_path() const;
    [[nodiscard]] ID3D12Resource* resolved_temporal() const;

private:
    void ensure_path_history();
    void ensure_temporal_history();

    graphics::Device&               graphics_;
    graphics::DescriptorHeap const &rtvs_, &srvs_;
    unsigned                        width_ = 0, height_ = 0;

    struct TemporalHistory {
        Microsoft::WRL::ComPtr<ID3D12Resource> color, surface;
    };

    std::array<TemporalHistory, 2> temporal_history_;
    DirectX::XMFLOAT4X4            temporal_previous_view_{}, temporal_camera_{};
    FrameOptions                   temporal_inputs_{};
    unsigned                       temporal_frames_ = 0;
    unsigned                       temporal_settle_ = 0;
    bool                           temporal_resolved_ = false;
    TemporalProjection             temporal_projection_{};

    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> path_history_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> path_denoise_;
    DirectX::XMFLOAT4X4                                   path_view_{};
    Microsoft::WRL::ComPtr<ID3D12Resource>                path_phase_target_;
    PathSchedule                                          path_;
    Microsoft::WRL::ComPtr<ID3D12Resource>                work_, queues_, arguments_;
    unsigned                                              capacity_ = 0;
    void record_wave(ID3D12GraphicsCommandList& list, PathPhase const& phase, PathWave const& wave, bool mesh_lights,
                     ID3D12CommandSignature& dispatch, ID3D12Resource* readback);
    // The slot survives a camera move so a validated proposal can still
    // read metadata. Only path_.samples() authorizes radiance accumulation.
    unsigned                   path_write_slot_ = 0;
    bool                       path_reprojection_ = false;
    unsigned                   path_previous_samples_ = 0;
    Output                     path_output_ = Output::Lighting;
    unsigned                   path_bounces_ = 0, path_seed_ = 0;
    unsigned                   path_contributions_ = 0;
    bool                       path_raster_primary_ = false;
    bool                       path_mesh_light_sampling_ = false;
    bool                       path_spectral_absorption_ = false;
    scene::DirectLightSampling path_direct_light_sampling_ = scene::DirectLightSampling::Exhaustive;
    AnalyticLightSelection     path_light_selection_ = AnalyticLightSelection::None;
    float                      path_near_ = 0, path_far_ = 0;
    std::array<float, 7U>      path_camera_medium_{};
};
} // namespace tajs::renderer
