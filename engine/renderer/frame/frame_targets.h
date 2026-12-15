#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
struct FramePlan;

struct PreviewTexture {
    static constexpr DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr auto        state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE;

    ID3D12Resource* resource = nullptr;
    unsigned        width = 0;
    unsigned        height = 0;
};

struct FrameTargets {
    FrameTargets(graphics::Device& graphics, graphics::DescriptorHeap const& rtvs, graphics::DescriptorHeap const& dsvs,
                 graphics::DescriptorHeap const& srvs)
        : graphics_(graphics), rtvs_(rtvs), dsvs_(dsvs), srvs_(srvs) {}

    graphics::Device&                      graphics_;
    graphics::DescriptorHeap const &       rtvs_, &dsvs_, &srvs_;
    unsigned                               width_ = 0, height_ = 0;
    unsigned                               display_width_ = 0, display_height_ = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> view_depth_, visibility_, lighting_, occlusion_, preview_, normals_, geometric_normals_,
        reflections_, material_preview_, motion_, surface_id_, opaque_radiance_, composited_radiance_;
    Microsoft::WRL::ComPtr<ID3D12Resource> primary_material_, primary_uv_, primary_coat_, primary_vertex_modulation_, view_layer_depth_,
        blended_refraction_depth_;

    Microsoft::WRL::ComPtr<ID3D12Resource> visibility_buffer_;
    Microsoft::WRL::ComPtr<ID3D12Resource> screen_diffuse_response_, specular_response_, reflection_source_;
    Microsoft::WRL::ComPtr<ID3D12Resource> hudless_preview_, overlay_preview_;

    bool resize(unsigned width, unsigned height, unsigned display_width = 0, unsigned display_height = 0);
    void prepare_passes(FramePlan const& plan);
    void prepare_primary();
    void prepare_visibility();
    Microsoft::WRL::ComPtr<ID3D12Resource> receiver_lights_, local_shadow_mask_;
    Microsoft::WRL::ComPtr<ID3D12Resource> evaluated_material_;
    [[nodiscard]] bool prepare_evaluated_material();
    [[nodiscard]] bool prepare_receiver_lights();
    [[nodiscard]] bool prepare_local_shadow_mask();
    [[nodiscard]] bool prepare_screen_diffuse();
    [[nodiscard]] bool prepare_specular_response(bool separate_source);
    void prepare_composition(bool view_layers, bool refractive_layers, bool blended_refraction);

private:
    bool pass_views_ready_ = false;
    void prepare_presentation();
    void retire(Microsoft::WRL::ComPtr<ID3D12Resource>& target);
    bool prepare_attachment(Microsoft::WRL::ComPtr<ID3D12Resource>& target, unsigned rtv, unsigned srv, DXGI_FORMAT format,
                            wchar_t const* name);
};
} // namespace tajs::renderer
