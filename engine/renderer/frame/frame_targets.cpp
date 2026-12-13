#include "engine/renderer/frame/frame_targets.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"

namespace tajs::renderer {
using namespace frame_layout;
using graphics::create_texture_2d;

bool FrameTargets::resize(unsigned width, unsigned height, unsigned display_width, unsigned display_height) {
    display_width = display_width == 0U ? width : display_width;
    display_height = display_height == 0U ? height : display_height;
    if (width == 0U || height == 0U ||
        (width == width_ && height == height_ && display_width == display_width_ && display_height == display_height_)) {
        return false;
    }
    auto&                       device = graphics_.native();
    constexpr D3D12_CLEAR_VALUE depth_clear{.Format = depth_format, .DepthStencil = {.Depth = 1.0F, .Stencil = 0U}};
    constexpr auto              lighting_clear = color_clear(lighting_format, light_background);
    constexpr auto              radiance_clear = color_clear(lighting_format, empty_background);
    constexpr auto              preview_clear = color_clear(PreviewTexture::format, preview_background);
    constexpr auto              occlusion_clear = color_clear(visibility_format, occlusion_background);
    constexpr auto              surface_clear = color_clear(scene_color_format, empty_background);
    auto                        view_depth =
        create_texture_2d(device, width, height, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                          D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear, L"Camera depth", graphics::MemorySubsystem::FrameTargets);
    auto visibility = create_texture_2d(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &occlusion_clear, L"Light visibility",
                                        graphics::MemorySubsystem::FrameTargets);
    auto lighting = create_texture_2d(device, width, height, lighting_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &lighting_clear, L"Scene-linear lighting",
                                      graphics::MemorySubsystem::FrameTargets);
    auto preview = create_texture_2d(device, display_width, display_height, PreviewTexture::format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                     PreviewTexture::state, &preview_clear, L"Display preview", graphics::MemorySubsystem::FrameTargets);
    auto occlusion = create_texture_2d(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &occlusion_clear, L"Ambient occlusion",
                                       graphics::MemorySubsystem::FrameTargets);
    auto normals = create_texture_2d(device, width, height, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &surface_clear, L"World normals and roughness",
                                     graphics::MemorySubsystem::FrameTargets);
    auto geometric_normals = create_texture_2d(device, width, height, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &surface_clear, L"Geometric normals",
                                               graphics::MemorySubsystem::FrameTargets);
    auto reflections = create_texture_2d(device, width, height, lighting_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &radiance_clear, L"Screen reflection hits",
                                         graphics::MemorySubsystem::FrameTargets);
    auto material_preview = create_texture_2d(device, width, height, lighting_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &radiance_clear, L"Material diagnostics",
                                              graphics::MemorySubsystem::FrameTargets);
    constexpr auto motion_clear = color_clear(motion_format, empty_background);
    constexpr auto id_clear = color_clear(surface_id_format, empty_background);
    auto           motion = create_texture_2d(device, width, height, motion_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &motion_clear, L"Surface motion vectors",
                                              graphics::MemorySubsystem::FrameTargets);
    auto           surface_id = create_texture_2d(device, width, height, surface_id_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                                  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &id_clear, L"Raster surface entity IDs",
                                                  graphics::MemorySubsystem::FrameTargets);
    if (preview_ != nullptr) {
        // CPU-only RTVs/DSVs are copied during recording. Earlier command lists keep their
        // own shader-visible descriptor versions, plus these backing resources until the fence.
        ID3D12Resource* retired[] = {view_depth_.Get(),
                                     visibility_.Get(),
                                     lighting_.Get(),
                                     occlusion_.Get(),
                                     preview_.Get(),
                                     normals_.Get(),
                                     geometric_normals_.Get(),
                                     reflections_.Get(),
                                     material_preview_.Get(),
                                     motion_.Get(),
                                     surface_id_.Get(),
                                     opaque_radiance_.Get(),
                                     composited_radiance_.Get(),
                                     primary_material_.Get(),
                                     primary_uv_.Get(),
                                     primary_coat_.Get(),
                                     primary_vertex_modulation_.Get(),
                                     view_layer_depth_.Get(),
                                     blended_refraction_depth_.Get(),
                                     visibility_buffer_.Get(),
                                     screen_diffuse_response_.Get(),
                                     specular_response_.Get(),
                                     receiver_lights_.Get(),
                                     hudless_preview_.Get(),
                                     overlay_preview_.Get()};
        graphics_.defer_release(retired);
    }
    view_depth_ = std::move(view_depth);
    visibility_ = std::move(visibility);
    lighting_ = std::move(lighting);
    preview_ = std::move(preview);
    occlusion_ = std::move(occlusion);
    normals_ = std::move(normals);
    geometric_normals_ = std::move(geometric_normals);
    reflections_ = std::move(reflections);
    material_preview_ = std::move(material_preview);
    motion_ = std::move(motion);
    surface_id_ = std::move(surface_id);
    opaque_radiance_.Reset();
    composited_radiance_.Reset();
    visibility_buffer_.Reset();
    screen_diffuse_response_.Reset();
    specular_response_.Reset();
    receiver_lights_.Reset();
    hudless_preview_.Reset();
    overlay_preview_.Reset();
    primary_material_.Reset();
    primary_uv_.Reset();
    primary_coat_.Reset();
    primary_vertex_modulation_.Reset();
    view_layer_depth_.Reset();
    blended_refraction_depth_.Reset();
    D3D12_SHADER_RESOURCE_VIEW_DESC null_primary{
        .Format = DXGI_FORMAT_R32G32_UINT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(primary_material_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(visibility_buffer_srv));
    null_primary.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(primary_uv_srv));
    null_primary.Format = scene_color_format;
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(primary_coat_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(primary_vertex_modulation_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(screen_diffuse_response_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(specular_response_srv));
    null_primary.Format = receiver_list_format;
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(receiver_lights_srv));
    null_primary.Format = lighting_format;
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(opaque_radiance_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(composited_radiance_srv));
    D3D12_DEPTH_STENCIL_VIEW_DESC depth_view{
        .Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsvs_.cpu(1U));
    depth_view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsvs_.cpu(2U));
    device.CreateRenderTargetView(visibility_.Get(), nullptr, rtvs_.cpu(0U));
    device.CreateRenderTargetView(lighting_.Get(), nullptr, rtvs_.cpu(1U));
    device.CreateRenderTargetView(preview_.Get(), nullptr, rtvs_.cpu(2U));
    device.CreateRenderTargetView(occlusion_.Get(), nullptr, rtvs_.cpu(3U));
    device.CreateRenderTargetView(normals_.Get(), nullptr, rtvs_.cpu(4U));
    device.CreateRenderTargetView(reflections_.Get(), nullptr, rtvs_.cpu(5U));
    device.CreateRenderTargetView(material_preview_.Get(), nullptr, rtvs_.cpu(6U));
    device.CreateRenderTargetView(geometric_normals_.Get(), nullptr, rtvs_.cpu(7U));
    device.CreateRenderTargetView(motion_.Get(), nullptr, rtvs_.cpu(motion_rtv));
    device.CreateRenderTargetView(surface_id_.Get(), nullptr, rtvs_.cpu(surface_id_rtv));
    shader_view(device, *motion_.Get(), motion_format, srvs_.cpu(motion_srv));
    shader_view(device, *surface_id_.Get(), surface_id_format, srvs_.cpu(surface_id_srv));
    shader_view(device, *motion_.Get(), motion_format, srvs_.cpu(static_cast<unsigned>(Output::MotionVectors)));
    // The common preview's floating t0 stays valid; SurfaceId reads its uint texture through t124.
    shader_view(device, *motion_.Get(), motion_format, srvs_.cpu(static_cast<unsigned>(Output::SurfaceId)));
    shader_view(device, *geometric_normals_.Get(), scene_color_format, srvs_.cpu(geometric_normal_srv));
    for (auto index = static_cast<unsigned>(Output::BaseColor); index <= static_cast<unsigned>(Output::Emission); ++index) {
        shader_view(device, *material_preview_.Get(), lighting_format, srvs_.cpu(index));
    }
    shader_view(device, *visibility_.Get(), visibility_format, srvs_.cpu(static_cast<unsigned>(Output::Visibility)));
    shader_view(device, *lighting_.Get(), lighting_format, srvs_.cpu(static_cast<unsigned>(Output::Lighting)));
    shader_view(device, *lighting_.Get(), lighting_format, srvs_.cpu(reflection_source_srv));
    shader_view(device, *material_preview_.Get(), lighting_format, srvs_.cpu(static_cast<unsigned>(Output::ProbeDiffuse)));
    shader_view(device, *occlusion_.Get(), visibility_format, srvs_.cpu(static_cast<unsigned>(Output::Occlusion)));
    shader_view(device, *view_depth_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(static_cast<unsigned>(Output::Depth)));
    shader_view(device, *normals_.Get(), scene_color_format, srvs_.cpu(static_cast<unsigned>(Output::Normals)));
    shader_view(device, *view_depth_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(primary_depth_srv));
    shader_view(device, *normals_.Get(), scene_color_format, srvs_.cpu(primary_normal_srv));
    shader_view(device, *reflections_.Get(), lighting_format, srvs_.cpu(static_cast<unsigned>(Output::Reflections)));
    width_ = width;
    height_ = height;
    display_width_ = display_width;
    display_height_ = display_height;
    return true;
}

void FrameTargets::prepare_presentation() {
    if (hudless_preview_)
        return;
    constexpr auto clear = color_clear(PreviewTexture::format, empty_background);
    constexpr auto scene_clear = color_clear(PreviewTexture::format, preview_background);
    auto scene = create_texture_2d(graphics_.native(), display_width_, display_height_, PreviewTexture::format,
                                   D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, PreviewTexture::state, &scene_clear, L"Scene-only presentation",
                                   graphics::MemorySubsystem::FrameTargets);
    auto overlay = create_texture_2d(graphics_.native(), display_width_, display_height_, PreviewTexture::format,
                                     D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, PreviewTexture::state, &clear,
                                     L"Premultiplied viewport overlays", graphics::MemorySubsystem::FrameTargets);
    graphics_.native().CreateRenderTargetView(scene.Get(), nullptr, rtvs_.cpu(hudless_preview_rtv));
    graphics_.native().CreateRenderTargetView(overlay.Get(), nullptr, rtvs_.cpu(overlay_preview_rtv));
    hudless_preview_ = std::move(scene);
    overlay_preview_ = std::move(overlay);
}

void FrameTargets::prepare_visibility() {
    if (visibility_buffer_) {
        return;
    }
    constexpr auto clear = color_clear(DXGI_FORMAT_R32G32_UINT, empty_background);
    auto buffer = create_texture_2d(graphics_.native(), width_, height_, DXGI_FORMAT_R32G32_UINT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, L"Visibility primitive identity",
                                    graphics::MemorySubsystem::FrameTargets);
    graphics_.native().CreateRenderTargetView(buffer.Get(), nullptr, rtvs_.cpu(visibility_buffer_rtv));
    shader_view(graphics_.native(), *buffer.Get(), DXGI_FORMAT_R32G32_UINT, srvs_.cpu(visibility_buffer_srv));
    visibility_buffer_ = std::move(buffer);
}

bool FrameTargets::prepare_receiver_lights() {
    if (receiver_lights_) {
        return true;
    }
    auto description = normals_->GetDesc();
    description.Width = (width_ + receiver_tile_size - 1U) / receiver_tile_size;
    description.Height = (height_ + receiver_tile_size - 1U) / receiver_tile_size;
    description.Format = receiver_list_format;
    receiver_lights_ = graphics::create_optional_resource(graphics_, description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                          L"Receiver light lists", graphics::MemorySubsystem::FrameTargets);
    if (!receiver_lights_) {
        return false;
    }
    auto& device = graphics_.native();
    device.CreateRenderTargetView(receiver_lights_.Get(), nullptr, rtvs_.cpu(receiver_lights_rtv));
    shader_view(device, *receiver_lights_.Get(), receiver_list_format, srvs_.cpu(receiver_lights_srv));
    return true;
}

bool FrameTargets::prepare_screen_diffuse() {
    return prepare_response(screen_diffuse_response_, screen_diffuse_response_rtv, screen_diffuse_response_srv,
                            L"Screen-space diffuse receiver response");
}

bool FrameTargets::prepare_specular_response() {
    return prepare_response(specular_response_, specular_response_rtv, specular_response_srv, L"Specular receiver response");
}

bool FrameTargets::prepare_response(Microsoft::WRL::ComPtr<ID3D12Resource>& response, unsigned rtv, unsigned srv, wchar_t const* name) {
    if (response) {
        return true;
    }
    constexpr auto clear = color_clear(scene_color_format, empty_background);
    auto&          device = graphics_.native();
    response = graphics::create_optional_resource(graphics_, normals_->GetDesc(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, name,
                                                  graphics::MemorySubsystem::FrameTargets, nullptr, &clear);
    if (!response) {
        return false;
    }
    device.CreateRenderTargetView(response.Get(), nullptr, rtvs_.cpu(rtv));
    shader_view(device, *response.Get(), scene_color_format, srvs_.cpu(srv));
    return true;
}

void FrameTargets::prepare_primary() {
    if (primary_material_ != nullptr) {
        return;
    }
    auto&          device = graphics_.native();
    constexpr auto writable = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto material_clear = color_clear(DXGI_FORMAT_R32G32_UINT, empty_background);
    constexpr auto uv_clear = color_clear(DXGI_FORMAT_R32G32B32A32_FLOAT, empty_background);
    constexpr auto coat_clear = color_clear(scene_color_format, empty_background);
    auto           material = create_texture_2d(device, width_, height_, DXGI_FORMAT_R32G32_UINT, writable, sampled, &material_clear,
                                                L"Primary material identity", graphics::MemorySubsystem::FrameTargets);
    auto           uv = create_texture_2d(device, width_, height_, DXGI_FORMAT_R32G32B32A32_FLOAT, writable, sampled, &uv_clear,
                                          L"Primary material coordinates", graphics::MemorySubsystem::FrameTargets);
    auto coat = create_texture_2d(device, width_, height_, scene_color_format, writable, sampled, &coat_clear, L"Primary coat normal",
                                  graphics::MemorySubsystem::FrameTargets);
    device.CreateRenderTargetView(material.Get(), nullptr, rtvs_.cpu(primary_material_rtv));
    device.CreateRenderTargetView(uv.Get(), nullptr, rtvs_.cpu(primary_uv_rtv));
    device.CreateRenderTargetView(coat.Get(), nullptr, rtvs_.cpu(primary_coat_rtv));
    auto vertex_modulation = create_texture_2d(device, width_, height_, scene_color_format, writable, sampled, &coat_clear,
                                               L"Primary vertex modulation", graphics::MemorySubsystem::FrameTargets);
    device.CreateRenderTargetView(vertex_modulation.Get(), nullptr, rtvs_.cpu(primary_vertex_modulation_rtv));
    shader_view(device, *vertex_modulation.Get(), scene_color_format, srvs_.cpu(primary_vertex_modulation_srv));
    shader_view(device, *material.Get(), DXGI_FORMAT_R32G32_UINT, srvs_.cpu(primary_material_srv));
    shader_view(device, *uv.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, srvs_.cpu(primary_uv_srv));
    shader_view(device, *coat.Get(), scene_color_format, srvs_.cpu(primary_coat_srv));
    primary_material_ = std::move(material);
    primary_uv_ = std::move(uv);
    primary_coat_ = std::move(coat);
    primary_vertex_modulation_ = std::move(vertex_modulation);
}

void FrameTargets::prepare_composition(bool const view_layers, bool const refractive_layers, bool const blended_refraction) {
    if (composited_radiance_ != nullptr && (!view_layers || opaque_radiance_ != nullptr) &&
        (!refractive_layers || view_layer_depth_ != nullptr) && (!blended_refraction || blended_refraction_depth_ != nullptr)) {
        return;
    }
    auto&          device = graphics_.native();
    constexpr auto writable = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    auto           composed = composited_radiance_;
    auto           opaque = opaque_radiance_;
    auto           layer_depth = view_layer_depth_;
    auto           blended_depth = blended_refraction_depth_;
    if (composed == nullptr) {
        composed = create_texture_2d(device, width_, height_, lighting_format, writable, sampled, nullptr,
                                     L"Composited radiance and reactive coverage", graphics::MemorySubsystem::FrameTargets);
    }
    if (view_layers && opaque == nullptr) {
        opaque = create_texture_2d(device, width_, height_, lighting_format, writable, sampled, nullptr,
                                   L"Opaque radiance before view layers", graphics::MemorySubsystem::FrameTargets);
    }
    constexpr D3D12_CLEAR_VALUE depth_clear{.Format = depth_format, .DepthStencil = {.Depth = 1.0F, .Stencil = 0U}};
    if (refractive_layers && layer_depth == nullptr) {
        layer_depth = create_texture_2d(device, width_, height_, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                        D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear, L"Nearest refractive view-layer depth",
                                        graphics::MemorySubsystem::FrameTargets);
    }
    if (blended_refraction && blended_depth == nullptr) {
        blended_depth = create_texture_2d(device, width_, height_, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear, L"Blended refractive section depth",
                                          graphics::MemorySubsystem::FrameTargets);
    }
    device.CreateRenderTargetView(composed.Get(), nullptr, rtvs_.cpu(composited_radiance_rtv));
    shader_view(device, *composed.Get(), lighting_format, srvs_.cpu(composited_radiance_srv));
    if (opaque != nullptr) {
        device.CreateRenderTargetView(opaque.Get(), nullptr, rtvs_.cpu(opaque_radiance_rtv));
        shader_view(device, *opaque.Get(), lighting_format, srvs_.cpu(opaque_radiance_srv));
    }
    if (layer_depth != nullptr) {
        D3D12_DEPTH_STENCIL_VIEW_DESC const depth_view{
            .Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
        device.CreateDepthStencilView(layer_depth.Get(), &depth_view, dsvs_.cpu(view_layer_depth_dsv));
    }
    if (blended_depth != nullptr) {
        D3D12_DEPTH_STENCIL_VIEW_DESC const depth_view{
            .Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
        device.CreateDepthStencilView(blended_depth.Get(), &depth_view, dsvs_.cpu(blended_refraction_depth_dsv));
    }
    composited_radiance_ = std::move(composed);
    opaque_radiance_ = std::move(opaque);
    view_layer_depth_ = std::move(layer_depth);
    blended_refraction_depth_ = std::move(blended_depth);
}
} // namespace tajs::renderer
