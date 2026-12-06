#include "engine/renderer/shadows/shadow_system.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_scene.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace tajs::renderer
    {
    using namespace DirectX;
    using namespace frame_layout;
    using graphics::Device;
    using graphics::create_texture_2d;

    ShadowSystem::ShadowSystem(Device & graphics, graphics::DescriptorHeap const & dsvs, graphics::DescriptorHeap const & srvs)
        : dsvs_(dsvs),
          local_shadows_(graphics),
          layer_budget_(LocalShadowMaps::layer_budget(graphics))
        {
        auto &            device = graphics . native();
        constexpr D3D12_CLEAR_VALUE clear{.Format = depth_format, .DepthStencil = {.Depth = 1.0F, .Stencil = 0U}};
        shadow_              = create_texture_2d(
                                    device,
                                    shadow_size,
                                    shadow_size,
                                    DXGI_FORMAT_R32_TYPELESS,
                                    D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                    &clear,
                                    L"Shadow depth / Shadow map"
                                   );
        constexpr D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D,
                                                .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
        device . CreateDepthStencilView(shadow_ . Get(), &view, dsvs_ . cpu(0U));
        shader_view(device, *shadow_ . Get(), DXGI_FORMAT_R32_FLOAT, srvs . cpu(static_cast <unsigned>(Output::ShadowMap)));
        local_shadows_ . write_srv(srvs . cpu(local_depth_srv));
        }

    void ShadowSystem::publish(
            scene::Bounds const & bounds,
            XMFLOAT3 const        direction,
            float const           clip_near,
            bool const            casters_changed,
            bool const            local_views_changed
            )
        {
        auto const  minimum    = XMLoadFloat3(&bounds . min);
        auto const  maximum    = XMLoadFloat3(&bounds . max);
        auto const  center     = (minimum + maximum) * 0.5F;
        auto const  light      = XMLoadFloat3(&direction);
        float const radius     = XMVectorGetX(XMVector3Length(maximum - minimum)) * 0.5F + 6.0F * clip_near;
        auto const  up         = std::abs(direction . y) > 0.98F ? XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F) : XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F);
        auto const  view       = XMMatrixLookAtLH(center + light * (2.0F * radius), center, up);
        auto const  projection = XMMatrixOrthographicLH(2.0F * radius, 2.0F * radius, radius * 0.9F, radius * 3.1F);
        XMFLOAT4X4  light_view_projection{};
        XMStoreFloat4x4(&light_view_projection, view * projection);
        static_assert(sizeof(XMFLOAT4X4) == 16U * sizeof(float));
        if (casters_changed || !std::ranges::equal(
                                                   std::as_bytes(std::span(&light_view_projection_, 1U)),
                                                   std::as_bytes(std::span(&light_view_projection, 1U))
                                                  ))
            {
            directional_ready_ = false;
            }
        if (casters_changed || local_views_changed)
            {
            local_ready_ = false;
            }
        light_view_projection_ = light_view_projection;
        XMStoreFloat4(&direction_to_light_, light);
        }

    void ShadowSystem::finish_frame(bool const directional, bool const local)
        {
        directional_ready_ = directional_ready_ || directional;
        local_ready_       = local_ready_ || local;
        }

    void ShadowSystem::record_directional(ID3D12GraphicsCommandList & list, RenderScene const & scene, ID3D12PipelineState & pipeline) const
        {
        Device::transition(
                           list,
                           *shadow_ . Get(),
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_DEPTH_WRITE
                          );
        viewport(list, shadow_size, shadow_size);
        auto const depth = dsvs_ . cpu(0U);
        list . OMSetRenderTargets(0U, nullptr, FALSE, &depth);
        list . ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
        list . SetPipelineState(&pipeline);
        scene . draw_shadows(list);
        Device::transition(
                           list,
                           *shadow_ . Get(),
                           D3D12_RESOURCE_STATE_DEPTH_WRITE,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                          );
        }

    void ShadowSystem::record_local(ID3D12GraphicsCommandList & list, RenderScene const & scene, ID3D12PipelineState & pipeline) const
        {
        local_shadows_ . begin_depth(list);
        viewport(list, LocalShadowMaps::extent, LocalShadowMaps::extent);
        list . SetPipelineState(&pipeline);
        auto const matrices = local_shadows_ . matrices();
        for (unsigned index = 0U; index < matrices . size(); ++index)
            {
            auto const depth = local_shadows_ . dsv(index);
            list . OMSetRenderTargets(0U, nullptr, FALSE, &depth);
            list . ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
            list . SetGraphicsRoot32BitConstants(2U, pass_constant_count, &matrices[index], 0U);
            scene . draw_shadows(list);
            }
        local_shadows_ . end_depth(list);
        }
    } // namespace tajs::renderer
