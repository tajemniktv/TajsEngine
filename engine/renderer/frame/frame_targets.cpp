#include "engine/renderer/frame/frame_targets.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/frame/frame_plan.h"

#include <initializer_list>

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
    constexpr auto              preview_clear = color_clear(PreviewTexture::format, preview_background);
    auto                        view_depth =
        create_texture_2d(device, width, height, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                          D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear, L"Camera depth", graphics::MemorySubsystem::FrameTargets);
    auto preview = create_texture_2d(device, display_width, display_height, PreviewTexture::format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                     PreviewTexture::state, &preview_clear, L"Display preview", graphics::MemorySubsystem::FrameTargets);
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
                                     reflection_source_.Get(),
                                     evaluated_material_.Get(),
                                     receiver_lights_.Get(),
                                     local_shadow_mask_.Get(),
                                     hudless_preview_.Get(),
                                     overlay_preview_.Get()};
        graphics_.defer_release(retired);
    }
    view_depth_ = std::move(view_depth);
    visibility_.Reset();
    lighting_.Reset();
    preview_ = std::move(preview);
    occlusion_.Reset();
    normals_.Reset();
    geometric_normals_.Reset();
    reflections_.Reset();
    material_preview_.Reset();
    motion_.Reset();
    surface_id_.Reset();
    opaque_radiance_.Reset();
    composited_radiance_.Reset();
    visibility_buffer_.Reset();
    screen_diffuse_response_.Reset();
    specular_response_.Reset();
    reflection_source_.Reset();
    evaluated_material_.Reset();
    receiver_lights_.Reset();
    local_shadow_mask_.Reset();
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
    null_primary.Format = local_shadow_mask_format;
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(local_shadow_mask_srv));
    null_primary.Format = lighting_format;
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(reflection_source_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(opaque_radiance_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(composited_radiance_srv));
    D3D12_DEPTH_STENCIL_VIEW_DESC depth_view{
        .Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsvs_.cpu(1U));
    depth_view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsvs_.cpu(2U));
    device.CreateRenderTargetView(preview_.Get(), nullptr, rtvs_.cpu(2U));
    shader_view(device, *view_depth_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(static_cast<unsigned>(Output::Depth)));
    shader_view(device, *view_depth_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(primary_depth_srv));
    pass_views_ready_ = false;
    width_ = width;
    height_ = height;
    display_width_ = display_width;
    display_height_ = display_height;
    return true;
}

void FrameTargets::retire(Microsoft::WRL::ComPtr<ID3D12Resource>& target) {
    if (target) {
        ID3D12Resource* const resources[]{target.Get()};
        graphics_.defer_release(resources);
        target.Reset();
    }
}

void FrameTargets::prepare_passes(FramePlan const& plan) {
    using Product = FrameProduct;
    auto const writes = plan.checked_writes();
    auto const produces = [writes](Product product) { return includes(writes, product); };
    auto&      device = graphics_.native();
    auto const null_view = [&](unsigned slot, DXGI_FORMAT format) {
        D3D12_SHADER_RESOURCE_VIEW_DESC const view{
            .Format = format,
            .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
            .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
        device.CreateShaderResourceView(nullptr, &view, srvs_.cpu(slot));
    };
    // Update every alias before the heap snapshot. Keep active targets intact
    // across frames, including partially populated reflection histories.
    auto const color = [&](bool needed, Microsoft::WRL::ComPtr<ID3D12Resource>& target, unsigned rtv, std::initializer_list<unsigned> slots,
                           D3D12_CLEAR_VALUE clear, wchar_t const* name) {
        if (pass_views_ready_ && needed == (target != nullptr)) {
            return;
        }
        if (!needed) {
            retire(target);
            for (auto slot : slots) {
                null_view(slot, clear.Format);
            }
            return;
        }
        if (!target) {
            target = create_texture_2d(device, width_, height_, clear.Format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, name, graphics::MemorySubsystem::FrameTargets);
        }
        device.CreateRenderTargetView(target.Get(), nullptr, rtvs_.cpu(rtv));
        for (auto slot : slots) {
            shader_view(device, *target.Get(), clear.Format, srvs_.cpu(slot));
        }
    };
    constexpr auto slot = [](Output output) { return static_cast<unsigned>(output); };
    constexpr auto occlusion_clear = color_clear(visibility_format, occlusion_background);
    constexpr auto radiance_clear = color_clear(lighting_format, empty_background);
    constexpr auto surface_clear = color_clear(scene_color_format, empty_background);
    color(produces(Product::Visibility), visibility_, 0U, {slot(Output::Visibility)}, occlusion_clear, L"Light visibility");
    color(produces(Product::Lighting), lighting_, 1U, {slot(Output::Lighting), base_lighting_srv},
          color_clear(lighting_format, light_background), L"Scene-linear lighting");
    color(produces(Product::Occlusion), occlusion_, 3U, {slot(Output::Occlusion)}, occlusion_clear, L"Ambient occlusion");
    color(produces(Product::SurfaceNormals), normals_, 4U, {slot(Output::Normals), primary_normal_srv}, surface_clear,
          L"World normals and roughness");
    color(produces(Product::Reflections), reflections_, 5U, {slot(Output::Reflections)}, radiance_clear, L"Reflection hits");
    bool const diffuse_source = produces(Product::ScreenDiffuseInputs) || produces(Product::ProbeDiffuse);
    color(diffuse_source || produces(Product::MaterialPreview), material_preview_, 6U,
          {slot(Output::TriangleIdentity), slot(Output::LinearDepth), slot(Output::WorldPosition), slot(Output::GeometricNormal),
           slot(Output::MaterialId), slot(Output::Uv0), slot(Output::VertexNormal), slot(Output::Tangent), slot(Output::BaseColor),
           slot(Output::Roughness), slot(Output::Metallic), slot(Output::Emission), slot(Output::ProbeDiffuse)},
          radiance_clear, L"Material and diffuse radiance");
    color(produces(Product::GeometricNormals), geometric_normals_, 7U, {geometric_normal_srv}, surface_clear, L"Geometric normals");
    // Surface ID preview binds a float texture at t0 and reads its uint data through t124.
    color(produces(Product::MotionVectors), motion_, motion_rtv, {motion_srv, slot(Output::MotionVectors), slot(Output::SurfaceId)},
          color_clear(motion_format, empty_background), L"Surface motion vectors");
    color(produces(Product::SurfaceId), surface_id_, surface_id_rtv, {surface_id_srv}, color_clear(surface_id_format, empty_background),
          L"Raster surface entity IDs");
    pass_views_ready_ = true;

    auto const release_unused = [&](bool needed, Microsoft::WRL::ComPtr<ID3D12Resource>& target, unsigned srv) {
        if (!needed && target) {
            null_view(srv, target->GetDesc().Format);
            retire(target);
        }
    };
    if (!produces(Product::EvaluatedMaterial) && evaluated_material_)
        retire(evaluated_material_);
    release_unused(produces(Product::ReceiverLights), receiver_lights_, receiver_lights_srv);
    release_unused(produces(Product::LocalShadowMask), local_shadow_mask_, local_shadow_mask_srv);
    release_unused(produces(Product::SpecularResponse), specular_response_, specular_response_srv);
    release_unused(produces(Product::ReflectionSource), reflection_source_, reflection_source_srv);
    release_unused(plan.needs_diffuse_response(), screen_diffuse_response_, screen_diffuse_response_srv);
    release_unused(produces(Product::PrimitiveVisibility), visibility_buffer_, visibility_buffer_srv);
    release_unused(produces(Product::SurfaceMaterial), primary_material_, primary_material_srv);
    release_unused(produces(Product::SurfaceMaterial), primary_uv_, primary_uv_srv);
    release_unused(produces(Product::SurfaceMaterial), primary_coat_, primary_coat_srv);
    release_unused(produces(Product::SurfaceMaterial), primary_vertex_modulation_, primary_vertex_modulation_srv);
    release_unused(produces(Product::CompositedRadiance), composited_radiance_, composited_radiance_srv);
    release_unused(produces(Product::OpaqueRadiance), opaque_radiance_, opaque_radiance_srv);
    if (!plan.executes(Stage::ViewLayers)) {
        retire(view_layer_depth_);
        retire(blended_refraction_depth_);
    }
    if (plan.effective.frame_generation) {
        prepare_presentation();
    } else {
        retire(hudless_preview_);
        retire(overlay_preview_);
    }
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
    auto description = view_depth_->GetDesc();
    description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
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

bool FrameTargets::prepare_evaluated_material() {
    if (evaluated_material_)
        return true;
    auto const bytes = static_cast<std::uint64_t>(width_) * height_ * evaluated_material_stride;
    // The planar material buffer uses 32-bit byte addresses.
    if (bytes > UINT32_MAX || bytes > D3D12_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_C_TERM * 1024ULL * 1024ULL)
        return false;
    auto const description = graphics::buffer_description(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    evaluated_material_ = graphics::create_optional_resource(graphics_, description, D3D12_RESOURCE_STATE_COMMON,
                                                             L"Evaluated material trial", graphics::MemorySubsystem::FrameTargets);
    return evaluated_material_ != nullptr;
}

bool FrameTargets::prepare_local_shadow_mask() {
    return prepare_attachment(local_shadow_mask_, local_shadow_mask_rtv, local_shadow_mask_srv, local_shadow_mask_format,
                              L"Local shadow mask");
}

bool FrameTargets::prepare_screen_diffuse() {
    return prepare_attachment(screen_diffuse_response_, screen_diffuse_response_rtv, screen_diffuse_response_srv, scene_color_format,
                              L"Screen-space diffuse receiver response");
}

bool FrameTargets::prepare_specular_response(bool separate_source) {
    return prepare_attachment(specular_response_, specular_response_rtv, specular_response_srv, scene_color_format,
                              L"Specular receiver response") &&
           (!separate_source || prepare_attachment(reflection_source_, reflection_source_rtv, reflection_source_srv, lighting_format,
                                                   L"Screen reflection radiance including emission"));
}

bool FrameTargets::prepare_attachment(Microsoft::WRL::ComPtr<ID3D12Resource>& target, unsigned rtv, unsigned srv, DXGI_FORMAT format,
                                      wchar_t const* name) {
    if (target) {
        return true;
    }
    auto const clear = color_clear(format, empty_background);
    auto&      device = graphics_.native();
    auto       description = view_depth_->GetDesc();
    description.Format = format;
    description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    target = graphics::create_optional_resource(graphics_, description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, name,
                                                graphics::MemorySubsystem::FrameTargets, nullptr, &clear);
    if (!target) {
        return false;
    }
    device.CreateRenderTargetView(target.Get(), nullptr, rtvs_.cpu(rtv));
    shader_view(device, *target.Get(), format, srvs_.cpu(srv));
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
    if (!refractive_layers) {
        retire(view_layer_depth_);
    }
    if (!blended_refraction) {
        retire(blended_refraction_depth_);
    }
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
