#include "engine/renderer/reconstruction/view_history.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/frame/frame_plan.h"

#include "engine/renderer/transport/path_wave.h"
#include <algorithm>
#include <bit>
#include <stdexcept>
#include <cmath>
#include <format>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::create_texture_2d;
using graphics::Device;
using Microsoft::WRL::ComPtr;

float radical_inverse(unsigned value, unsigned const base) {
    auto const inverse = 1.0F / static_cast<float>(base);
    float      position = inverse;
    float      result = 0.0F;
    while (value != 0U) {
        result += static_cast<float>(value % base) * position;
        value /= base;
        position *= inverse;
    }
    return result;
}

XMFLOAT2 halton_pixels(unsigned phase) { return {radical_inverse(phase, 2U) - .5F, .5F - radical_inverse(phase, 3U)}; }
} // namespace

void ViewHistory::resize(unsigned const width, unsigned const height) {
    if (path_history_[0U] != nullptr || temporal_history_[0U].color != nullptr) {
        ID3D12Resource* retired[] = {path_history_[0U].Get(),
                                     path_history_[1U].Get(),
                                     temporal_history_[0U].color.Get(),
                                     temporal_history_[0U].surface.Get(),
                                     temporal_history_[1U].color.Get(),
                                     temporal_history_[1U].surface.Get(),
                                     path_denoise_[0U].Get(),
                                     path_denoise_[1U].Get(),
                                     path_phase_target_.Get(),
                                     work_.Get(),
                                     queues_.Get(),
                                     arguments_.Get()};
        graphics_.defer_release(retired);
    }
    width_ = width;
    height_ = height;
    path_history_ = {};
    path_denoise_ = {};
    path_phase_target_.Reset();
    work_.Reset();
    queues_.Reset();
    arguments_.Reset();
    capacity_ = 0;
    temporal_history_ = {};
    invalidate_scene();
}

void ViewHistory::scene_changed(bool const reset_temporal) {
    if (reset_temporal) {
        invalidate_scene();
    } else {
        path_.reset();
        if (temporal_frames_ != 0U) {
            temporal_settle_ = temporal_phases;
        }
    }
}

void ViewHistory::invalidate_scene() {
    path_.reset();
    temporal_frames_ = 0U;
    temporal_settle_ = 0U;
    temporal_resolved_ = false;
}

void ViewHistory::lighting_changed() {
    if (temporal_frames_ != 0U) {
        temporal_frames_ = 0U;
        temporal_resolved_ = false;
        temporal_settle_ = temporal_phases;
    }
}

XMMATRIX ViewHistory::begin_temporal(XMMATRIX const& view, XMMATRIX const& projection, scene::Camera const& camera,
                                     FrameOptions const& options) {
    ensure_temporal_history();
    XMFLOAT4X4 stable_view{};
    XMStoreFloat4x4(&stable_view, view * projection);
    TemporalProjection const lens(projection, camera.near_distance_m, camera.far_distance_m);
    if (!same_temporal_lighting_inputs(options, temporal_inputs_) || lens != temporal_projection_) {
        temporal_frames_ = 0U;
    }
    temporal_projection_ = lens;
    if (temporal_frames_ == 0U || !same_history_transform(stable_view, temporal_camera_)) {
        temporal_settle_ = temporal_phases;
        temporal_camera_ = stable_view;
    }
    auto const phase = temporal_frames_ % temporal_phases + 1U;
    return ProjectionJitter{width_, height_}.apply(projection, halton_pixels(phase));
}

void ViewHistory::begin_path(XMFLOAT4X4 const& view_projection, scene::Camera const& camera, FrameOptions const& options,
                             bool const raster_primary) {
    ensure_path_history();
    std::array<float, 7U> medium{};
    if (options.participating_media) {
        medium = {camera.medium_absorption.x, camera.medium_absorption.y, camera.medium_absorption.z, camera.medium_scattering.x,
                  camera.medium_scattering.y, camera.medium_scattering.z, camera.medium_anisotropy};
    }
    bool const medium_changed = medium != path_camera_medium_;
    if (medium_changed) {
        lighting_changed();
    }
    // Interactive and reference work may share storage, never a partial grid
    // or running mean. A longer mean also cannot satisfy a shorter capture.
    if (path_seed_ != options.path_seed || (options.path_restart_at_target && path_.samples() >= path_sample_limit(options)) ||
        path_output_ != options.output || path_.samples() > path_sample_limit(options) || path_bounces_ != options.reference_bounces ||
        path_raster_primary_ != raster_primary || path_contributions_ != options.contribution_mask() ||
        path_reprojection_ != options.reproject_light_proposals || path_mesh_light_sampling_ != options.mesh_light_sampling ||
        path_spectral_absorption_ != options.spectral_absorption || path_direct_light_sampling_ != options.direct_light_sampling ||
        path_light_selection_ != options.light_selection || path_near_ != camera.near_distance_m || path_far_ != camera.far_distance_m ||
        medium_changed || !same_history_transform(path_view_, view_projection)) {
        path_view_ = view_projection;
        path_output_ = options.output;
        path_bounces_ = options.reference_bounces;
        path_seed_ = options.path_seed;
        path_contributions_ = options.contribution_mask();
        path_raster_primary_ = raster_primary;
        path_reprojection_ = options.reproject_light_proposals;
        path_mesh_light_sampling_ = options.mesh_light_sampling;
        path_spectral_absorption_ = options.spectral_absorption;
        path_direct_light_sampling_ = options.direct_light_sampling;
        path_light_selection_ = options.light_selection;
        path_near_ = camera.near_distance_m;
        path_far_ = camera.far_distance_m;
        path_camera_medium_ = medium;
        path_.reset();
    }
}

PathPhase ViewHistory::schedule_path(FrameOptions const& options, PathPhaseTiming timing, FrameExecution execution,
                                     std::size_t light_count) {
    auto const phase = path_.next(width_, height_, options, timing, execution, light_count);
    if (phase.refines_preview() &&
        (!path_phase_target_ || path_phase_target_->GetDesc().Width < phase.width || path_phase_target_->GetDesc().Height < phase.height)) {
        auto& device = graphics_.native();
        auto  target = create_texture_2d(device, phase.width, phase.height, reference_format, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, L"Path preview samples",
                                         graphics::MemorySubsystem::Reconstruction);
        if (path_phase_target_) {
            ID3D12Resource* retired[] = {path_phase_target_.Get()};
            graphics_.defer_release(retired);
        }
        device.CreateUnorderedAccessView(target.Get(), nullptr, nullptr, srvs_.cpu(path_preview_uav));
        shader_view(device, *target.Get(), reference_format, srvs_.cpu(path_phase_srv));
        path_phase_target_ = std::move(target);
    }
    return phase;
}

XMMATRIX ViewHistory::jitter_path_projection(XMMATRIX const& projection, bool const accumulate) const {
    auto const phase = (accumulate ? path_samples() : path_previous_samples_) + 1U;
    return ProjectionJitter{width_, height_}.apply(projection, halton_pixels(phase));
}

void ViewHistory::finish_frame(XMFLOAT4X4 const& view_projection, FrameOptions const& options, PathPhase const& phase,
                               bool const temporal) {
    if (phase.completed_samples() != 0U) {
        path_previous_samples_ = path_samples();
        path_write_slot_ ^= 1U;
    }
    path_.finish(phase);
    temporal_resolved_ = temporal;
    if (temporal) {
        temporal_previous_view_ = view_projection;
        temporal_inputs_ = options;
        ++temporal_frames_;
        if (temporal_settle_ != 0U) {
            --temporal_settle_;
        }
    } else {
        temporal_frames_ = 0U;
        temporal_settle_ = 0U;
    }
}

ViewHistory::Image ViewHistory::preview_image(bool const path, bool const accumulate) const {
    if (path) {
        auto const slot = accumulate || path_samples() == 0U ? path_write_slot_ : 1U - path_write_slot_;
        return {path_color_srv + slot, path_history_[slot].Get()};
    }
    return {temporal_color_srv + temporal_frames_ % 2U, temporal_history_[temporal_frames_ % 2U].color.Get()};
}

ID3D12Resource* ViewHistory::resolved_path() const { return path_samples() != 0U ? path_history_[1U - path_write_slot_].Get() : nullptr; }

ID3D12Resource* ViewHistory::resolved_temporal() const {
    return temporal_resolved_ ? temporal_history_[(temporal_frames_ - 1U) % 2U].color.Get() : nullptr;
}

void ViewHistory::ensure_path_history() {
    if (path_history_.front() != nullptr) {
        return;
    }
    auto&                                  device = graphics_.native();
    constexpr auto                         clear = color_clear(reference_format, empty_background);
    std::array<ComPtr<ID3D12Resource>, 2U> histories;
    for (unsigned index = 0U; index < histories.size(); ++index) {
        histories[index] = create_texture_2d(
            device, width_, height_, reference_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, L"Reference path history", graphics::MemorySubsystem::Reconstruction);
        device.CreateRenderTargetView(histories[index].Get(), nullptr, rtvs_.cpu(path_target_rtv + index));
        device.CreateUnorderedAccessView(histories[index].Get(), nullptr, nullptr, srvs_.cpu(path_output_uav + index));
        shader_view(device, *histories[index].Get(), reference_format, srvs_.cpu(path_color_srv + index));
    }
    path_history_ = std::move(histories);
}

void ViewHistory::record_wave(ID3D12GraphicsCommandList& list, PathPhase const& phase, PathWave const& wave, bool mesh_lights,
                              ID3D12CommandSignature& dispatch, ID3D12Resource* readback) {
    auto const count = phase.pixel_samples();
    if (!count || count > PathSchedule::bounce_slots)
        throw std::logic_error("Invalid wavefront path batch");
    constexpr auto storage = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto indirect = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    constexpr auto sync = D3D12_BARRIER_SYNC_COMPUTE_SHADING;
    // DXIL structured strides are 76 and 424 bytes. Round the reservations
    // up to 16 bytes to keep the second root UAV aligned even for one path.
    constexpr unsigned ray_bytes = 80U;
    constexpr unsigned interaction_bytes = 432U;
    if (capacity_ < count) {
        auto const buffer = [&](unsigned bytes, wchar_t const* name) {
            return graphics::create_buffer(graphics_.native(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, name,
                                           graphics::MemorySubsystem::Reconstruction, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        };
        unsigned const capacity = std::bit_ceil(static_cast<unsigned>(count));
        // Separate structured UAV ranges for persistent rays and transient hits.
        auto       work = buffer((ray_bytes + interaction_bytes) * capacity, L"Path state");
        auto const packets = (capacity + path_packet_size - 1U) / path_packet_size;
        auto       queues = buffer(8U + path_counter_bytes + 2U * packets * 8U, L"Path queues");
        auto       arguments = buffer(sizeof(D3D12_DISPATCH_ARGUMENTS), L"Path dispatch");
        if (capacity_) {
            ID3D12Resource* retired[]{work_.Get(), queues_.Get(), arguments_.Get()};
            graphics_.defer_release(retired);
        }
        work_ = std::move(work);
        queues_ = std::move(queues);
        arguments_ = std::move(arguments);
        capacity_ = capacity;
        for (auto* resource : {work_.Get(), queues_.Get(), arguments_.Get()})
            Device::transition(list, *resource, D3D12_RESOURCE_STATE_COMMON, storage);
    } else {
        Device::order_uav(list, work_.Get(), sync);
        Device::order_uav(list, queues_.Get(), sync);
    }
    list.SetComputeRootUnorderedAccessView(path_work_root, work_->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(path_interaction_root, work_->GetGPUVirtualAddress() + capacity_ * ray_bytes);
    list.SetComputeRootUnorderedAccessView(path_queue_root, queues_->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(path_arguments_root, arguments_->GetGPUVirtualAddress());
    auto const grid = [&](auto const& pipeline, char const* label) {
        auto const detail = gpu_detail(list, label);
        list.SetPipelineState(pipeline.Get());
        list.Dispatch((phase.width + 7U) / 8U, (phase.height + 7U) / 8U, 1U);
    };
    list.SetComputeRoot32BitConstant(path_iteration_root, readback ? 1U : 0U, 1U);
    grid(wave.generate, "Path generation");
    for (unsigned bounce = 0; bounce < path_bounces_; ++bounce) {
        list.SetComputeRoot32BitConstant(path_iteration_root, bounce, 0U);
        Device::order_uav(list, queues_.Get(), sync);
        {
            auto const detail = gpu_detail(list, "Path queue advance");
            list.SetPipelineState(wave.advance.Get());
            list.Dispatch(1U, 1U, 1U);
        }
        Device::transition(list, *arguments_.Get(), storage, indirect);
        Device::order_uav(list, queues_.Get(), sync);
        auto const run = [&](auto const& pipeline, char const* label) {
            Device::order_uav(list, work_.Get(), sync);
            auto const detail = gpu_detail(list, label);
            list.SetPipelineState(pipeline.Get());
            list.ExecuteIndirect(&dispatch, 1U, arguments_.Get(), 0U, nullptr, 0U);
        };
        if (bounce || !path_raster_primary_)
            run(wave.traverse, "Path traversal");
        run(wave.shade, "Path shading");
        run(wave.shadow, "Path shadow");
        if (bounce + 1U < path_bounces_) {
            if (mesh_lights)
                run(wave.mesh_light, "Path mesh light");
            run(wave.continuation, "Path continuation");
        }
        Device::transition(list, *arguments_.Get(), indirect, storage);
    }
    Device::order_uav(list, work_.Get(), sync);
    grid(wave.accumulate, "Path accumulation");
    if (readback) {
        Device::transition(list, *queues_.Get(), storage, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list.CopyBufferRegion(readback, 0U, queues_.Get(), 8U, path_bounces_ * sizeof(PathBounceCounters));
        Device::transition(list, *queues_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, storage);
    }
}

void ViewHistory::record_path(ID3D12GraphicsCommandList& list, XMMATRIX const& inverse_view, ID3D12PipelineState& pipeline,
                              PathPhase const& phase, PathWave const* wave, bool mesh_lights, ID3D12CommandSignature& dispatch,
                              ID3D12Resource* readback) {
    unsigned const next = path_write_slot_;
    auto&          target = phase.refines_preview() ? *path_phase_target_.Get() : *path_history_[next].Get();
    list.SetComputeRootDescriptorTable(1U, srvs_.gpu(path_color_srv + 1U - next));
    list.SetComputeRootDescriptorTable(3U, srvs_.gpu(path_data_srv));
    list.SetComputeRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
    list.SetComputeRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    XMFLOAT4X4 matrix{};
    XMStoreFloat4x4(&matrix, inverse_view);
    list.SetComputeRoot32BitConstants(2U, pass_constant_count, &matrix, 0U);
    bool const                    preview = phase.refines_preview();
    std::array<unsigned, 4> const region{preview ? 0U : phase.x, preview ? 0U : phase.y, phase.width, phase.height};
    list.SetComputeRoot32BitConstants(path_region_root, 4U, region.data(), 0U);
    list.SetComputeRootDescriptorTable(path_output_root, srvs_.gpu(preview ? path_preview_uav : path_output_uav + next));
    auto&          previous = *path_history_[1U - next].Get();
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    Device::transition(list, previous, sampled, read);
    auto state = sampled;
    // A cut can reuse a history slot containing an unrelated camera.
    if (!preview && phase.index == 0U && phase.count > 1U && !path_samples()) {
        constexpr float empty[4]{};
        state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        Device::transition(list, target, sampled, state);
        list.ClearRenderTargetView(rtvs_.cpu(path_target_rtv + next), empty, 0, nullptr);
    }
    Device::transition(list, target, state, write);
    if (wave) {
        record_wave(list, phase, *wave, mesh_lights, dispatch, readback);
    } else {
        list.SetPipelineState(&pipeline);
        auto const detail = gpu_detail(list, "Path integration dispatch");
        list.Dispatch((phase.width + 7U) / 8U, (phase.height + 7U) / 8U, 1U);
    }
    Device::transition(list, target, write, sampled);
    Device::transition(list, previous, read, sampled);
}

void ViewHistory::resolve_path_phase(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline) const {
    unsigned const next = path_write_slot_;
    auto&          target = *path_history_[next].Get();
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(path_phase_srv));
    Device::transition(list, target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const rtv = rtvs_.cpu(path_target_rtv + next);
    list.OMSetRenderTargets(1U, &rtv, FALSE, nullptr);
    viewport(list, width_, height_);
    list.SetPipelineState(&pipeline);
    {
        auto const detail = gpu_detail(list, "Phase accumulation draw");
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
    Device::transition(list, target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void ViewHistory::ensure_temporal_history() {
    if (temporal_history_.front().color != nullptr) {
        return;
    }
    auto&                           device = graphics_.native();
    constexpr auto                  render_target = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    constexpr auto                  sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    std::array<TemporalHistory, 2U> histories;
    for (unsigned index = 0U; index < histories.size(); ++index) {
        auto& history = histories[index];
        history.color = create_texture_2d(device, width_, height_, lighting_format, render_target, sampled, nullptr,
                                          L"Temporal scene-linear history", graphics::MemorySubsystem::Reconstruction);
        history.surface = create_texture_2d(device, width_, height_, DXGI_FORMAT_R32G32B32A32_UINT, render_target, sampled, nullptr,
                                            L"Temporal depth and entity history", graphics::MemorySubsystem::Reconstruction);
        device.CreateRenderTargetView(history.color.Get(), nullptr, rtvs_.cpu(temporal_target_rtv + index * 2U));
        device.CreateRenderTargetView(history.surface.Get(), nullptr, rtvs_.cpu(temporal_target_rtv + index * 2U + 1U));
        shader_view(device, *history.color.Get(), lighting_format, srvs_.cpu(temporal_color_srv + index));
        shader_view(device, *history.surface.Get(), DXGI_FORMAT_R32G32B32A32_UINT, srvs_.cpu(temporal_depth_srv + index));
    }
    temporal_history_ = std::move(histories);
}

void ViewHistory::prepare_denoise() {
    if (path_denoise_.front() != nullptr) {
        return;
    }
    std::array<ComPtr<ID3D12Resource>, 2U> targets;
    auto&                                  device = graphics_.native();
    for (unsigned index = 0U; index < targets.size(); ++index) {
        targets[index] = create_texture_2d(device, width_, height_, reference_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, L"Display path denoising",
                                           graphics::MemorySubsystem::Reconstruction);
    }
    for (unsigned index = 0U; index < targets.size(); ++index) {
        device.CreateRenderTargetView(targets[index].Get(), nullptr, rtvs_.cpu(path_denoise_rtv + index));
        shader_view(device, *targets[index].Get(), reference_format, srvs_.cpu(path_denoise_srv + index));
    }
    path_denoise_ = std::move(targets);
}

ViewHistory::Image ViewHistory::denoised_image() const {
    constexpr unsigned index = (path_denoise_iterations - 1U) % 2U;
    return {path_denoise_srv + index, path_denoise_[index].Get()};
}

void ViewHistory::record_denoise(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline, bool const accumulated) const {
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto writable = D3D12_RESOURCE_STATE_RENDER_TARGET;
    auto           source = preview_image(true, accumulated).srv;
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
    list.SetPipelineState(&pipeline);
    viewport(list, width_, height_);
    for (unsigned pass = 0U; pass < path_denoise_iterations; ++pass) {
        auto const scope = gpu_detail(list, [&] { return std::format("Iteration {} (step {})", pass + 1U, 1U << pass); });
        auto const index = pass % 2U;
        auto&      target = *path_denoise_[index].Get();
        Device::transition(list, target, sampled, writable);
        auto const rtv = rtvs_.cpu(path_denoise_rtv + index);
        list.OMSetRenderTargets(1U, &rtv, FALSE, nullptr);
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(source));
        std::array<unsigned, pass_constant_count> const parameters{1U << pass};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
        list.DrawInstanced(3U, 1U, 0U, 0U);
        Device::transition(list, target, writable, sampled);
        source = path_denoise_srv + index;
    }
}

unsigned ViewHistory::previous_temporal_surface_srv() const {
    // Bind a valid unsigned texture even when the pass has no readable history.
    return temporal_valid() ? temporal_depth_srv + 1U - temporal_frames_ % 2U : surface_id_srv;
}

void ViewHistory::record_temporal(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline) const {
    unsigned const next = temporal_frames_ % 2U;
    auto const&    target = temporal_history_[next];
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(composited_radiance_srv));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(temporal_color_srv + 1U - next));
    list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(temporal_depth_srv + 1U - next));
    constexpr auto render_target = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    Device::transition(list, *target.color.Get(), sampled, render_target);
    Device::transition(list, *target.surface.Get(), sampled, render_target);
    {
        auto const       scope = gpu_detail(list, "Temporal resolve draw");
        std::array const views{rtvs_.cpu(temporal_target_rtv + next * 2U), rtvs_.cpu(temporal_target_rtv + next * 2U + 1U)};
        list.OMSetRenderTargets(graphics::d3d_uint<views.size()>(), views.data(), FALSE, nullptr);
        viewport(list, width_, height_);
        list.SetPipelineState(&pipeline);
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }

    Device::transition(list, *target.color.Get(), render_target, sampled);
    Device::transition(list, *target.surface.Get(), render_target, sampled);
}
} // namespace tajs::renderer
