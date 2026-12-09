#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/geometry/primitive_pipeline.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
class FramePipelines {
public:
    FramePipelines(graphics::Device& graphics, std::filesystem::path const& assets, unsigned material_capacity,
                   graphics::DescriptorHeap const& material_samplers);

private:
    friend class Renderer;

    [[nodiscard]] PrimitivePipelines geometry(ID3D12PipelineState* triangles) const;
    void prepare_ray_diagnostics(graphics::Device& device);
    std::filesystem::path                                                                      shader_directory_;
    std::string                                                                                material_shader_suffix_;
    std::vector<std::byte>                                                                     root_signature_bytes_;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC                                                         ray_diagnostic_template_{};
    std::map<ID3D12PipelineState*, std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 2>> topology_pipelines_;

    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> ray_diagnostic_root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> path_counter_pipeline_, path_opaque_counter_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> shadow_pipeline_, local_shadow_pipeline_, lighting_pipeline_, preview_pipeline_,
        outline_pipeline_, overlay_pipeline_, occlusion_pipeline_, ray_ao_pipeline_, surface_pipeline_, reflections_pipeline_,
        material_pipeline_, sky_pipeline_, path_pipeline_, path_opaque_pipeline_, hybrid_reflections_pipeline_, temporal_pipeline_,
        probe_pipeline_, composition_pipeline_, view_layer_pipeline_, refractive_layer_pipeline_, path_denoise_pipeline_,
        shared_surface_pipeline_, software_primary_pipeline_, primary_lighting_pipeline_, primary_visibility_pipeline_,
        primary_material_pipeline_, blended_refraction_depth_pipeline_, blended_refraction_pipeline_, visibility_identity_pipeline_,
        visibility_depth_pipeline_, visibility_resolve_pipeline_, visibility_resolve_shared_pipeline_, visibility_lighting_pipeline_,
        surface_prepassed_pipeline_, shared_surface_prepassed_pipeline_;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, techniques.size()> visibility_pipelines_;
};
} // namespace tajs::renderer
