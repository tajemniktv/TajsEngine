#include "engine/renderer/indirect/diffuse_probes.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"

#include <cmath>
#include <cstring>

namespace tajs::renderer
    {
    using namespace DirectX;
    using namespace frame_layout;
    using graphics::create_texture_2d;
    using graphics::Device;

    void DiffuseProbes::prepare(const scene::Bounds & bounds, float requested_spacing, float radius)
        {
        constexpr unsigned axis_limit   = 256;
        constexpr unsigned probe_budget = 4096;
        const XMFLOAT3     extent{
                bounds . max . x - bounds . min . x,
                bounds . max . y - bounds . min . y,
                bounds . max . z - bounds . min . z
                };
        const auto dimension = [](float length, float spacing)
            {
            return static_cast <unsigned>(std::min(std::ceil(length / spacing) + 2, static_cast <float>(axis_limit)));
            };
        auto spacing = std::max(
                                {
                                requested_spacing,
                                extent . x / (axis_limit - 3),
                                extent . y / (axis_limit - 3),
                                extent . z / (axis_limit - 3)
                                }
                               );
        std::array < unsigned, 3 > dimensions{
                dimension(extent . x, spacing),
                dimension(extent . y, spacing),
                dimension(extent . z, spacing)
                };
        while (dimensions[0] * dimensions[1] * dimensions[2] > probe_budget)
            {
            spacing    *= 1.25f;
            dimensions = {dimension(extent . x, spacing), dimension(extent . y, spacing), dimension(extent . z, spacing)};
            }
        const XMFLOAT4 origin_spacing{
                bounds . min . x - 0.5f * spacing,
                bounds . min . y - 0.5f * spacing,
                bounds . min . z - 0.5f * spacing,
                spacing
                };
        if (!probe_atlas_ || dimensions != probe_dimensions_)
            {
            const auto clear  = color_clear(lighting_format, empty_background);
            auto &     device = graphics_ . native();
            auto       atlas  = create_texture_2d(
                                           device,
                                           dimensions[0] * dimensions[1],
                                           dimensions[2] * 6,
                                           lighting_format,
                                           D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                           &clear,
                                           L"World diffuse probes"
                                          );
            if (probe_atlas_)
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
        if (std::memcmp(&origin_spacing, &probe_origin_spacing_, sizeof(origin_spacing)) != 0 ||
            probe_radius_ != radius)
            {
            probe_origin_spacing_ = origin_spacing;
            probe_radius_         = radius;
            valid_                = false;
            }
        }

    void DiffuseProbes::record(ID3D12GraphicsCommandList & list, ID3D12PipelineState & pipeline) const
        {
        constexpr auto sampled      = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        Device::transition(list, *probe_atlas_ . Get(), sampled, target_state);
        viewport(list, probe_dimensions_[0] * probe_dimensions_[1], probe_dimensions_[2] * 6);
        const auto view = rtvs_ . cpu(probe_rtv);
        list . OMSetRenderTargets(1, &view, FALSE, nullptr);
        list . SetGraphicsRootDescriptorTable(4, srvs_ . gpu(ray_nodes_srv));
        list . SetGraphicsRootDescriptorTable(5, srvs_ . gpu(ray_triangles_srv));
        list . SetPipelineState(&pipeline);
        list . DrawInstanced(3, 1, 0, 0);
        Device::transition(list, *probe_atlas_ . Get(), target_state, sampled);
        }
    } // namespace tajs::renderer
