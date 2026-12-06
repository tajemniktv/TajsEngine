#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <array>
#include <d3d12.h>

namespace tajs::renderer::frame_layout
    {
    constexpr unsigned    shadow_size            = 2048;
    constexpr DXGI_FORMAT depth_format           = DXGI_FORMAT_D32_FLOAT;
    constexpr DXGI_FORMAT visibility_format      = DXGI_FORMAT_R8_UNORM;
    constexpr DXGI_FORMAT scene_color_format     = DXGI_FORMAT_R16G16B16A16_FLOAT;
    constexpr DXGI_FORMAT lighting_format        = DXGI_FORMAT_R32G32B32A32_FLOAT;
    constexpr DXGI_FORMAT reference_format       = DXGI_FORMAT_R32G32B32A32_FLOAT;
    constexpr unsigned    path_target_rtv        = 8;
    constexpr unsigned    temporal_target_rtv    = path_target_rtv + 2;
    constexpr unsigned    probe_rtv              = temporal_target_rtv + 4;
    constexpr unsigned    motion_rtv             = probe_rtv + 1;
    constexpr unsigned    surface_id_rtv         = motion_rtv + 1;
    constexpr DXGI_FORMAT motion_format          = DXGI_FORMAT_R32G32B32A32_FLOAT;
    constexpr DXGI_FORMAT surface_id_format      = DXGI_FORMAT_R32G32_UINT;
    constexpr unsigned    temporal_phases        = 8;
    constexpr unsigned    ray_nodes_srv          = static_cast <unsigned>(outputs . size());
    constexpr unsigned    ray_triangles_srv      = ray_nodes_srv + 1;
    constexpr unsigned    material_sampler_count = 9;
    constexpr unsigned    lights_srv             = ray_triangles_srv + 1;
    constexpr unsigned    ray_blas_srv           = lights_srv + 1;
    constexpr unsigned    ray_instances_srv      = lights_srv + 2;
    constexpr unsigned    ray_materials_srv      = lights_srv + 3;
    constexpr unsigned    environment_srv        = lights_srv + 4;
    constexpr unsigned    local_depth_srv        = lights_srv + 5;
    constexpr unsigned    local_matrices_srv     = lights_srv + 6;
    constexpr unsigned    geometric_normal_srv   = lights_srv + 7;
    constexpr unsigned    surface_id_srv         = lights_srv + 8;            // t124
    constexpr unsigned    reflection_source_srv  = lights_srv + 9;            // t125 in the material and scene descriptor table
    constexpr unsigned    probe_atlas_srv        = reflection_source_srv + 1; // t126
    constexpr unsigned    motion_srv             = probe_atlas_srv + 1;       // t127
    constexpr unsigned    scene_table_size       = motion_srv + 1 - lights_srv;
    constexpr unsigned    surface_instances_root = 9;
    constexpr unsigned    path_color_srv         = motion_srv + 1;
    constexpr unsigned    temporal_color_srv     = path_color_srv + 2;
    constexpr unsigned    temporal_depth_srv     = temporal_color_srv + 2;
    constexpr unsigned    material_texture_srv   = temporal_depth_srv + 2;
    constexpr unsigned    pass_constant_count    = 16;
    constexpr auto        sampled_depth          = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    constexpr std::array light_background{0.13F, 0.26F, 0.47F, 1.0F};
    constexpr std::array visibility_background{0.12F, 0.0F, 0.0F, 1.0F};
    constexpr std::array occlusion_background{1.0F, 0.0F, 0.0F, 1.0F};
    constexpr std::array preview_background{0.06F, 0.07F, 0.08F, 1.0F};
    constexpr std::array empty_background{0.0F, 0.0F, 0.0F, 0.0F};

    constexpr D3D12_CLEAR_VALUE color_clear(DXGI_FORMAT const format, std::array <float, 4U> const & color)
        {
        return {.Format = format, .Color = {color[0], color[1], color[2], color[3]}};
        }

    inline void shader_view(
            ID3D12Device &              device,
            ID3D12Resource &            resource,
            DXGI_FORMAT const           format,
            D3D12_CPU_DESCRIPTOR_HANDLE const handle
            )
        {
        D3D12_SHADER_RESOURCE_VIEW_DESC const view{
                .Format                  = format,
                .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2D               = {.MostDetailedMip = 0, .MipLevels = 1, .PlaneSlice = 0, .ResourceMinLODClamp = 0}
                };
        device . CreateShaderResourceView(&resource, &view, handle);
        }

    inline void structured_view(
            ID3D12Device &              device,
            ID3D12Resource *            resource,
            unsigned const              count,
            unsigned const              stride,
            D3D12_CPU_DESCRIPTOR_HANDLE const handle
            )
        {
        D3D12_SHADER_RESOURCE_VIEW_DESC const view{
                .Format                  = DXGI_FORMAT_UNKNOWN,
                .ViewDimension           = D3D12_SRV_DIMENSION_BUFFER,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Buffer                  = {.FirstElement = 0, .NumElements = count, .StructureByteStride = stride, .Flags = D3D12_BUFFER_SRV_FLAG_NONE}
                };
        device . CreateShaderResourceView(resource, &view, handle);
        }

    inline void viewport(
            ID3D12GraphicsCommandList & list,
            unsigned const              width,
            unsigned const              height,
            unsigned const              left = 0,
            unsigned const              top  = 0
            )
        {
        D3D12_VIEWPORT const view{
                .TopLeftX = static_cast <float>(left),
                .TopLeftY = static_cast <float>(top),
                .Width = static_cast <float>(width),
                .Height = static_cast <float>(height),
                .MinDepth = 0,
                .MaxDepth = 1
                };
        D3D12_RECT const scissor{
                .left = static_cast <LONG>(left),
                .top = static_cast <LONG>(top),
                .right = static_cast <LONG>(left + width),
                .bottom = static_cast <LONG>(top + height)
                };
        list . RSSetViewports(1, &view);
        list . RSSetScissorRects(1, &scissor);
        }
    } // namespace tajs::renderer::frame_layout
