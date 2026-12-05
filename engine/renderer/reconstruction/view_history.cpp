#include "engine/renderer/reconstruction/view_history.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/frame/frame_plan.h"

#include <algorithm>
#include <span>

namespace tajs::renderer
    {
    namespace
        {
        using namespace DirectX;
        using namespace frame_layout;
        using graphics::create_texture_2d;
        using graphics::Device;
        using Microsoft::WRL::ComPtr;

        bool same_view(const XMFLOAT4X4 & left, const XMFLOAT4X4 & right)
            {
            static_assert(sizeof(XMFLOAT4X4) == 16 * sizeof(float));
            return std::ranges::equal(std::as_bytes(std::span(&left, 1)), std::as_bytes(std::span(&right, 1)));
            }

        float radical_inverse(unsigned value, unsigned base)
            {
            const auto inverse  = 1.0f / static_cast <float>(base);
            float      position = inverse;
            float      result   = 0;
            while (value != 0)
                {
                result   += static_cast <float>(value % base) * position;
                value    /= base;
                position *= inverse;
                }
            return result;
            }
        } // namespace

    void ViewHistory::resize(unsigned width, unsigned height)
        {
        if (path_history_[0] || temporal_history_[0] . color)
            {
            ID3D12Resource * retired[] = {
                    path_history_[0] . Get(),
                    path_history_[1] . Get(),
                    temporal_history_[0] . color . Get(),
                    temporal_history_[0] . surface . Get(),
                    temporal_history_[1] . color . Get(),
                    temporal_history_[1] . surface . Get()
                    };
            graphics_ . defer_release(retired);
            }
        width_            = width;
        height_           = height;
        path_history_     = {};
        temporal_history_ = {};
        invalidate_scene();
        }

    void ViewHistory::scene_changed(bool reset_temporal)
        {
        if (reset_temporal)
            {
            invalidate_scene();
            }
        else
            {
            path_samples_ = 0;
            if (temporal_frames_ != 0)
                {
                temporal_settle_ = temporal_phases;
                }
            }
        }

    void ViewHistory::invalidate_scene()
        {
        path_samples_      = 0;
        temporal_frames_   = 0;
        temporal_settle_   = 0;
        temporal_resolved_ = false;
        }

    XMMATRIX ViewHistory::begin_temporal(
            const XMMATRIX &      view,
            const XMMATRIX &      projection,
            const scene::Camera & camera,
            const FrameOptions &  options
            )
        {
        ensure_temporal_history();
        XMFLOAT4X4 stable_view{};
        XMStoreFloat4x4(&stable_view, view * projection);
        if (!same_temporal_lighting_inputs(options, temporal_inputs_) ||
            camera . near_distance_m != temporal_near_ || camera . far_distance_m != temporal_far_)
            {
            temporal_frames_ = 0;
            }
        temporal_near_ = camera . near_distance_m;
        temporal_far_  = camera . far_distance_m;
        if (temporal_frames_ == 0 || !same_view(stable_view, temporal_camera_))
            {
            temporal_settle_ = temporal_phases;
            temporal_camera_ = stable_view;
            }
        const auto phase = temporal_frames_ % temporal_phases + 1;
        XMFLOAT4X4 matrix{};
        XMStoreFloat4x4(&matrix, projection);
        matrix . _31 += 2.0f * (radical_inverse(phase, 2) - 0.5f) / static_cast <float>(width_);
        matrix . _32 += 2.0f * (radical_inverse(phase, 3) - 0.5f) / static_cast <float>(height_);
        return XMLoadFloat4x4(&matrix);
        }

    void ViewHistory::begin_path(const XMFLOAT4X4 & view_projection, const scene::Camera & camera, unsigned bounces)
        {
        ensure_path_history();
        if (path_bounces_ != bounces || path_near_ != camera . near_distance_m || path_far_ != camera . far_distance_m ||
            !same_view(path_view_, view_projection))
            {
            path_view_    = view_projection;
            path_bounces_ = bounces;
            path_near_    = camera . near_distance_m;
            path_far_     = camera . far_distance_m;
            path_samples_ = 0;
            }
        }

    void ViewHistory::finish_frame(
            const XMFLOAT4X4 &   view_projection,
            const FrameOptions & options,
            bool                 accumulated,
            bool                 temporal
            )
        {
        path_samples_      += accumulated ? 1 : 0;
        temporal_resolved_ = temporal;
        if (temporal)
            {
            temporal_previous_view_ = view_projection;
            temporal_inputs_        = options;
            ++temporal_frames_;
            if (temporal_settle_ != 0)
                {
                --temporal_settle_;
                }
            }
        else
            {
            temporal_frames_ = 0;
            temporal_settle_ = 0;
            }
        }

    unsigned ViewHistory::preview_srv(bool path, bool accumulate) const
        {
        if (path)
            {
            const auto sample = accumulate || path_samples_ == 0 ? path_samples_ : path_samples_ - 1;
            return path_color_srv + sample % 2;
            }
        return temporal_color_srv + temporal_frames_ % 2;
        }

    ID3D12Resource * ViewHistory::resolved_path() const
        {
        return path_samples_ != 0 ? path_history_[(path_samples_ - 1) % 2] . Get() : nullptr;
        }

    ID3D12Resource * ViewHistory::resolved_temporal() const
        {
        return temporal_resolved_ ? temporal_history_[(temporal_frames_ - 1) % 2] . color . Get() : nullptr;
        }

    void ViewHistory::ensure_path_history()
        {
        if (path_history_ . front())
            {
            return;
            }
        auto &                                  device = graphics_ . native();
        const auto                              clear  = color_clear(reference_format, empty_background);
        std::array <ComPtr <ID3D12Resource>, 2> histories;
        for (unsigned index = 0; index < histories . size(); ++index)
            {
            histories[index] = create_texture_2d(
                                                 device,
                                                 width_,
                                                 height_,
                                                 reference_format,
                                                 D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                 &clear,
                                                 L"Reference path history"
                                                );
            device . CreateRenderTargetView(histories[index] . Get(), nullptr, rtvs_ . cpu(path_target_rtv + index));
            shader_view(device, *histories[index] . Get(), reference_format, srvs_ . cpu(path_color_srv + index));
            }
        path_history_ = std::move(histories);
        }

    void ViewHistory::record_path(ID3D12GraphicsCommandList & list, const XMMATRIX & inverse_view, ID3D12PipelineState & pipeline) const
        {
        const unsigned next   = path_samples_ % 2;
        auto &         target = *path_history_[next] . Get();
        list . SetGraphicsRootDescriptorTable(1, srvs_ . gpu(path_color_srv + 1 - next));
        list . SetGraphicsRootDescriptorTable(4, srvs_ . gpu(ray_nodes_srv));
        list . SetGraphicsRootDescriptorTable(5, srvs_ . gpu(ray_triangles_srv));
        XMFLOAT4X4 matrix{};
        XMStoreFloat4x4(&matrix, inverse_view);
        list . SetGraphicsRoot32BitConstants(2, pass_constant_count, &matrix, 0);
        Device::transition(list, target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const auto rtv = rtvs_ . cpu(path_target_rtv + next);
        list . OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        viewport(list, width_, height_);
        list . SetPipelineState(&pipeline);
        list . DrawInstanced(3, 1, 0, 0);
        Device::transition(list, target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }

    void ViewHistory::ensure_temporal_history()
        {
        if (temporal_history_ . front() . color)
            {
            return;
            }
        auto &                          device        = graphics_ . native();
        constexpr auto                  render_target = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        constexpr auto                  sampled       = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        std::array <TemporalHistory, 2> histories;
        for (unsigned index = 0; index < histories . size(); ++index)
            {
            auto & history  = histories[index];
            history . color = create_texture_2d(
                                                device,
                                                width_,
                                                height_,
                                                lighting_format,
                                                render_target,
                                                sampled,
                                                nullptr,
                                                L"Temporal scene-linear history"
                                               );
            history . surface = create_texture_2d(
                                                  device,
                                                  width_,
                                                  height_,
                                                  DXGI_FORMAT_R32G32B32A32_UINT,
                                                  render_target,
                                                  sampled,
                                                  nullptr,
                                                  L"Temporal depth and entity history"
                                                 );
            device . CreateRenderTargetView(history . color . Get(), nullptr, rtvs_ . cpu(temporal_target_rtv + index * 2));
            device . CreateRenderTargetView(history . surface . Get(), nullptr, rtvs_ . cpu(temporal_target_rtv + index * 2 + 1));
            shader_view(device, *history . color . Get(), lighting_format, srvs_ . cpu(temporal_color_srv + index));
            shader_view(device, *history . surface . Get(), DXGI_FORMAT_R32G32B32A32_UINT, srvs_ . cpu(temporal_depth_srv + index));
            }
        temporal_history_ = std::move(histories);
        }

    void ViewHistory::record_temporal(ID3D12GraphicsCommandList & list, ID3D12PipelineState & pipeline) const
        {
        const unsigned next   = temporal_frames_ % 2;
        const auto &   target = temporal_history_[next];
        list . SetGraphicsRootDescriptorTable(1, srvs_ . gpu(static_cast <unsigned>(Output::Lighting)));
        list . SetGraphicsRootDescriptorTable(3, srvs_ . gpu(static_cast <unsigned>(Output::Depth)));
        list . SetGraphicsRootDescriptorTable(4, srvs_ . gpu(temporal_color_srv + 1 - next));
        list . SetGraphicsRootDescriptorTable(5, srvs_ . gpu(temporal_depth_srv + 1 - next));
        constexpr auto render_target = D3D12_RESOURCE_STATE_RENDER_TARGET;
        constexpr auto sampled       = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        Device::transition(list, *target . color . Get(), sampled, render_target);
        Device::transition(list, *target . surface . Get(), sampled, render_target);
        const D3D12_CPU_DESCRIPTOR_HANDLE views[] = {
                rtvs_ . cpu(temporal_target_rtv + next * 2),
                rtvs_ . cpu(temporal_target_rtv + next * 2 + 1)
                };
        list . OMSetRenderTargets(static_cast <UINT>(std::size(views)), views, FALSE, nullptr);
        viewport(list, width_, height_);
        list . SetPipelineState(&pipeline);
        list . DrawInstanced(3, 1, 0, 0);
        Device::transition(list, *target . color . Get(), render_target, sampled);
        Device::transition(list, *target . surface . Get(), render_target, sampled);
        }
    } // namespace tajs::renderer
