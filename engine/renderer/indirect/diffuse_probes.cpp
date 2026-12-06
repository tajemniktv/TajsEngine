#include "engine/renderer/indirect/diffuse_probes.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace tajs::renderer
    {
    using namespace DirectX;
    using namespace frame_layout;
    using graphics::create_texture_2d;
    using graphics::Device;

    bool DiffuseProbes::prepare(scene::Bounds const & bounds, float requested_spacing, float const radius)
        {
        if (!std::isfinite(requested_spacing) || requested_spacing <= 0.0F || !std::isfinite(radius) || radius <= 0.0F)
            {
            return false;
            }
        constexpr unsigned axis_limit   = 256U;
        constexpr unsigned probe_budget = 4096U;
        XMFLOAT3 const     extent{
                bounds . max . x - bounds . min . x,
                bounds . max . y - bounds . min . y,
                bounds . max . z - bounds . min . z
                };
        if (!std::isfinite(extent . x) || !std::isfinite(extent . y) || !std::isfinite(extent . z) ||
            std::min({extent . x, extent . y, extent . z}) < 0.0F)
            {
            return false;
            }
        auto const dimension = [](float const length, float const spacing)
            {
            return static_cast <unsigned>(std::min(std::ceil(length / spacing) + 2.0F, static_cast <float>(axis_limit)));
            };
        constexpr auto max_axis_span = static_cast <float>(axis_limit - 3U);
        auto spacing = std::max(
                                {
                                requested_spacing,
                                extent . x / max_axis_span,
                                extent . y / max_axis_span,
                                extent . z / max_axis_span
                                }
                               );
        std::array dimensions{
                dimension(extent . x, spacing),
                dimension(extent . y, spacing),
                dimension(extent . z, spacing)
                };
        while (dimensions[0U] * dimensions[1U] * dimensions[2U] > probe_budget)
            {
            spacing    *= 1.25F;
            dimensions = {dimension(extent . x, spacing), dimension(extent . y, spacing), dimension(extent . z, spacing)};
            }
        XMFLOAT4 const origin_spacing{
                bounds . min . x - 0.5F * spacing,
                bounds . min . y - 0.5F * spacing,
                bounds . min . z - 0.5F * spacing,
                spacing
                };
        auto const valid_axis = [spacing](float const origin, unsigned const count)
            {
            // The shader computes this span before adding the origin, so both must be finite.
            float const span = static_cast <float>(count - 1U) * spacing;
            return std::isfinite(span) && std::isfinite(origin + span);
            };
        if (!valid_axis(origin_spacing . x, dimensions[0U]) || !valid_axis(origin_spacing . y, dimensions[1U]) ||
            !valid_axis(origin_spacing . z, dimensions[2U]))
            {
            return false;
            }
        if (probe_atlas_ == nullptr || dimensions != probe_dimensions_)
            {
            constexpr auto clear = color_clear(lighting_format, empty_background);
            auto &     device = graphics_ . native();
            auto       atlas  = create_texture_2d(
                                           device,
                                           dimensions[0U] * dimensions[1U],
                                           dimensions[2U] * 6U,
                                           lighting_format,
                                           D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                           &clear,
                                           L"World diffuse probes"
                                          );
            if (probe_atlas_ != nullptr)
                {
                ID3D12Resource * retired[] = {probe_atlas_ . Get()};
                graphics_ . defer_release(retired);
                }
            probe_atlas_ = std::move(atlas);
            device . CreateRenderTargetView(probe_atlas_ . Get(), nullptr, rtvs_ . cpu(probe_rtv));
            shader_view(device, *probe_atlas_ . Get(), lighting_format, srvs_ . cpu(probe_atlas_srv));
            probe_dimensions_ = dimensions;
            valid_            = false;
            }
        static_assert(sizeof(XMFLOAT4) == 4U * sizeof(float));
        if (!std::ranges::equal(std::as_bytes(std::span(&origin_spacing, 1U)), std::as_bytes(std::span(&probe_origin_spacing_, 1U))) ||
            probe_radius_ != radius)
            {
            probe_origin_spacing_ = origin_spacing;
            probe_radius_         = radius;
            valid_                = false;
            }
        return true;
        }

    void DiffuseProbes::record(ID3D12GraphicsCommandList & list, ID3D12PipelineState & pipeline) const
        {
        constexpr auto sampled      = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        Device::transition(list, *probe_atlas_ . Get(), sampled, target_state);
        viewport(list, probe_dimensions_[0U] * probe_dimensions_[1U], probe_dimensions_[2U] * 6U);
        auto const view = rtvs_ . cpu(probe_rtv);
        list . OMSetRenderTargets(1U, &view, FALSE, nullptr);
        list . SetGraphicsRootDescriptorTable(4U, srvs_ . gpu(ray_nodes_srv));
        list . SetGraphicsRootDescriptorTable(5U, srvs_ . gpu(ray_triangles_srv));
        list . SetPipelineState(&pipeline);
        list . DrawInstanced(3U, 1U, 0U, 0U);
        Device::transition(list, *probe_atlas_ . Get(), target_state, sampled);
        }
    } // namespace tajs::renderer
