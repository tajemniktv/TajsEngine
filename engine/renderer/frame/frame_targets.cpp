#include "engine/renderer/frame/frame_targets.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"

namespace tajs::renderer
    {
    using namespace frame_layout;
    using graphics::create_texture_2d;

    bool FrameTargets::resize(unsigned width, unsigned height)
        {
        if (width == 0U || height == 0U || (width == width_ && height == height_))
            {
            return false;
            }
        auto &            device = graphics_ . native();
        constexpr D3D12_CLEAR_VALUE depth_clear{.Format = depth_format, .DepthStencil = {.Depth = 1.0F, .Stencil = 0U}};
        constexpr auto visibility_clear = color_clear(visibility_format, visibility_background);
        constexpr auto lighting_clear   = color_clear(lighting_format, light_background);
        constexpr auto radiance_clear   = color_clear(lighting_format, empty_background);
        constexpr auto preview_clear    = color_clear(PreviewTexture::format, preview_background);
        constexpr auto occlusion_clear  = color_clear(visibility_format, occlusion_background);
        constexpr auto surface_clear    = color_clear(scene_color_format, empty_background);
        auto       view_depth       = create_texture_2d(
                                            device,
                                            width,
                                            height,
                                            DXGI_FORMAT_R32_TYPELESS,
                                            D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                            D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                            &depth_clear,
                                            L"Camera depth"
                                           );
        auto visibility = create_texture_2d(
                                            device,
                                            width,
                                            height,
                                            visibility_format,
                                            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                            &visibility_clear,
                                            L"Light visibility"
                                           );
        auto lighting = create_texture_2d(
                                          device,
                                          width,
                                          height,
                                          lighting_format,
                                          D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                          &lighting_clear,
                                          L"Scene-linear lighting"
                                         );
        auto preview = create_texture_2d(
                                         device,
                                         width,
                                         height,
                                         PreviewTexture::format,
                                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                         PreviewTexture::state,
                                         &preview_clear,
                                         L"Display preview"
                                        );
        auto occlusion = create_texture_2d(
                                           device,
                                           width,
                                           height,
                                           visibility_format,
                                           D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                           &occlusion_clear,
                                           L"Ambient occlusion"
                                          );
        auto normals = create_texture_2d(
                                         device,
                                         width,
                                         height,
                                         scene_color_format,
                                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                         &surface_clear,
                                         L"World normals and roughness"
                                        );
        auto geometric_normals = create_texture_2d(
                                                   device,
                                                   width,
                                                   height,
                                                   scene_color_format,
                                                   D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                   &surface_clear,
                                                   L"Geometric normals"
                                                  );
        auto reflections = create_texture_2d(
                                             device,
                                             width,
                                             height,
                                             lighting_format,
                                             D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                             &radiance_clear,
                                             L"Screen reflection hits"
                                            );
        auto material_preview = create_texture_2d(
                                                  device,
                                                  width,
                                                  height,
                                                  lighting_format,
                                                  D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                                  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                  &radiance_clear,
                                                  L"Material diagnostics"
                                                 );
        constexpr auto motion_clear = color_clear(motion_format, empty_background);
        constexpr auto id_clear     = color_clear(surface_id_format, empty_background);
        auto       motion       = create_texture_2d(
                                        device,
                                        width,
                                        height,
                                        motion_format,
                                        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                        &motion_clear,
                                        L"Surface motion vectors"
                                       );
        auto surface_id = create_texture_2d(
                                            device,
                                            width,
                                            height,
                                            surface_id_format,
                                            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                            &id_clear,
                                            L"Raster surface entity IDs"
                                           );
        if (preview_ != nullptr)
            {
            // CPU-only RTVs/DSVs are copied during recording. Earlier command lists keep their
            // own shader-visible descriptor versions, plus these backing resources until the fence.
            ID3D12Resource * retired[] = {
                    view_depth_ . Get(),
                    visibility_ . Get(),
                    lighting_ . Get(),
                    occlusion_ . Get(),
                    preview_ . Get(),
                    normals_ . Get(),
                    geometric_normals_ . Get(),
                    reflections_ . Get(),
                    material_preview_ . Get(),
                    motion_ . Get(),
                    surface_id_ . Get()
                    };
            graphics_ . defer_release(retired);
            }
        view_depth_        = std::move(view_depth);
        visibility_        = std::move(visibility);
        lighting_          = std::move(lighting);
        preview_           = std::move(preview);
        occlusion_         = std::move(occlusion);
        normals_           = std::move(normals);
        geometric_normals_ = std::move(geometric_normals);
        reflections_       = std::move(reflections);
        material_preview_  = std::move(material_preview);
        motion_            = std::move(motion);
        surface_id_        = std::move(surface_id);
        D3D12_DEPTH_STENCIL_VIEW_DESC depth_view{.Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D,
                                                .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
        device . CreateDepthStencilView(view_depth_ . Get(), &depth_view, dsvs_ . cpu(1U));
        depth_view . Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
        device . CreateDepthStencilView(view_depth_ . Get(), &depth_view, dsvs_ . cpu(2U));
        device . CreateRenderTargetView(visibility_ . Get(), nullptr, rtvs_ . cpu(0U));
        device . CreateRenderTargetView(lighting_ . Get(), nullptr, rtvs_ . cpu(1U));
        device . CreateRenderTargetView(preview_ . Get(), nullptr, rtvs_ . cpu(2U));
        device . CreateRenderTargetView(occlusion_ . Get(), nullptr, rtvs_ . cpu(3U));
        device . CreateRenderTargetView(normals_ . Get(), nullptr, rtvs_ . cpu(4U));
        device . CreateRenderTargetView(reflections_ . Get(), nullptr, rtvs_ . cpu(5U));
        device . CreateRenderTargetView(material_preview_ . Get(), nullptr, rtvs_ . cpu(6U));
        device . CreateRenderTargetView(geometric_normals_ . Get(), nullptr, rtvs_ . cpu(7U));
        device . CreateRenderTargetView(motion_ . Get(), nullptr, rtvs_ . cpu(motion_rtv));
        device . CreateRenderTargetView(surface_id_ . Get(), nullptr, rtvs_ . cpu(surface_id_rtv));
        shader_view(device, *motion_ . Get(), motion_format, srvs_ . cpu(motion_srv));
        shader_view(device, *surface_id_ . Get(), surface_id_format, srvs_ . cpu(surface_id_srv));
        shader_view(device, *motion_ . Get(), motion_format, srvs_ . cpu(static_cast <unsigned>(Output::MotionVectors)));
        // The common preview's floating t0 stays valid; SurfaceId reads its uint texture through t124.
        shader_view(device, *motion_ . Get(), motion_format, srvs_ . cpu(static_cast <unsigned>(Output::SurfaceId)));
        shader_view(device, *geometric_normals_ . Get(), scene_color_format, srvs_ . cpu(geometric_normal_srv));
        for (auto index = static_cast <unsigned>(Output::BaseColor); index <= static_cast <unsigned>(Output::Emission); ++index)
            {
            shader_view(device, *material_preview_ . Get(), lighting_format, srvs_ . cpu(index));
            }
        shader_view(device, *visibility_ . Get(), visibility_format, srvs_ . cpu(static_cast <unsigned>(Output::Visibility)));
        shader_view(device, *lighting_ . Get(), lighting_format, srvs_ . cpu(static_cast <unsigned>(Output::Lighting)));
        shader_view(device, *lighting_ . Get(), lighting_format, srvs_ . cpu(reflection_source_srv));
        shader_view(device, *material_preview_ . Get(), lighting_format, srvs_ . cpu(static_cast <unsigned>(Output::ProbeDiffuse)));
        shader_view(device, *occlusion_ . Get(), visibility_format, srvs_ . cpu(static_cast <unsigned>(Output::Occlusion)));
        shader_view(device, *view_depth_ . Get(), DXGI_FORMAT_R32_FLOAT, srvs_ . cpu(static_cast <unsigned>(Output::Depth)));
        shader_view(device, *normals_ . Get(), scene_color_format, srvs_ . cpu(static_cast <unsigned>(Output::Normals)));
        shader_view(device, *reflections_ . Get(), lighting_format, srvs_ . cpu(static_cast <unsigned>(Output::Reflections)));
        width_  = width;
        height_ = height;
        return true;
        }
    } // namespace tajs::renderer
