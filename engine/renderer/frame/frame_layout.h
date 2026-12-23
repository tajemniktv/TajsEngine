#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <array>
#include <d3d12.h>

namespace tajs::renderer::frame_layout {
constexpr unsigned    shadow_size = 2048;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT visibility_format = DXGI_FORMAT_R8_UNORM;
constexpr unsigned    evaluated_material_stride = 96U;
constexpr DXGI_FORMAT scene_color_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT lighting_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr DXGI_FORMAT reference_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr unsigned    path_target_rtv = 8;
constexpr unsigned    temporal_target_rtv = path_target_rtv + 2;
constexpr unsigned    probe_rtv = temporal_target_rtv + 4;
constexpr unsigned    motion_rtv = probe_rtv + 1;
constexpr unsigned    surface_id_rtv = motion_rtv + 1;
constexpr unsigned    opaque_radiance_rtv = surface_id_rtv + 1;
constexpr unsigned    composited_radiance_rtv = opaque_radiance_rtv + 1;
constexpr unsigned    path_denoise_rtv = composited_radiance_rtv + 1;
constexpr unsigned    primary_material_rtv = path_denoise_rtv + 2;
constexpr unsigned    primary_uv_rtv = primary_material_rtv + 1;
constexpr unsigned    primary_coat_rtv = primary_uv_rtv + 1;
constexpr unsigned    primary_vertex_modulation_rtv = primary_coat_rtv + 1;
constexpr unsigned    visibility_buffer_rtv = primary_vertex_modulation_rtv + 1;
constexpr unsigned    hudless_preview_rtv = visibility_buffer_rtv + 1;
constexpr unsigned    overlay_preview_rtv = hudless_preview_rtv + 1;
constexpr unsigned    screen_diffuse_response_rtv = overlay_preview_rtv + 1;
constexpr unsigned    specular_response_rtv = screen_diffuse_response_rtv + 1;
constexpr unsigned    reflection_source_rtv = specular_response_rtv + 1;
constexpr unsigned    receiver_lights_rtv = reflection_source_rtv + 1;
constexpr unsigned    local_shadow_mask_rtv = receiver_lights_rtv + 1;
constexpr unsigned    atmosphere_rtv = local_shadow_mask_rtv + 1;
constexpr unsigned    frame_rtv_count = atmosphere_rtv + 4;
constexpr unsigned    receiver_tile_size = 8U;
constexpr DXGI_FORMAT receiver_list_format = DXGI_FORMAT_R32G32B32A32_UINT;
constexpr DXGI_FORMAT local_shadow_mask_format = DXGI_FORMAT_R32G32_UINT;
constexpr unsigned    view_layer_depth_dsv = 3;
constexpr unsigned    blended_refraction_depth_dsv = view_layer_depth_dsv + 1;
constexpr unsigned    frame_dsv_count = blended_refraction_depth_dsv + 1;
constexpr unsigned    path_denoise_iterations = 3;
constexpr DXGI_FORMAT motion_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr DXGI_FORMAT surface_id_format = DXGI_FORMAT_R32G32_UINT;
constexpr unsigned    temporal_phases = 8;
constexpr unsigned    ray_nodes_srv = static_cast<unsigned>(outputs.size());
constexpr unsigned    ray_triangles_srv = ray_nodes_srv + 1;
constexpr unsigned    material_sampler_count = 9;
constexpr unsigned    lights_srv = ray_triangles_srv + 1;
constexpr unsigned    ray_blas_srv = lights_srv + 1;
constexpr unsigned    ray_instances_srv = lights_srv + 2;
constexpr unsigned    ray_materials_srv = lights_srv + 3;
constexpr unsigned    environment_srv = lights_srv + 4;
constexpr unsigned    local_depth_srv = lights_srv + 5;
constexpr unsigned    local_matrices_srv = lights_srv + 6;
constexpr unsigned    geometric_normal_srv = lights_srv + 7;
constexpr unsigned    surface_id_srv = lights_srv + 8;         // t124
constexpr unsigned    base_lighting_srv = lights_srv + 9;      // t125 in the material and scene descriptor table
constexpr unsigned    probe_atlas_srv = base_lighting_srv + 1; // t126
constexpr unsigned    motion_srv = probe_atlas_srv + 1;        // t127
// Fixed scene register t116 begins at lights_srv. t128..135 belong to lighting/GI;
// t136..143 belong to primary surfaces, ordered view layers and reconstruction.
constexpr unsigned lighting_extension_srv = lights_srv + (128U - 116U);
constexpr unsigned directional_cascade_srv = lights_srv + (129U - 116U);
constexpr unsigned directional_cascade_data_srv = lights_srv + (130U - 116U);
constexpr unsigned probe_metadata_srv = lights_srv + (131U - 116U);
constexpr unsigned probe_updates_srv = lights_srv + (132U - 116U);
constexpr unsigned visibility_geometry_srv = lights_srv + (133U - 116U);
constexpr unsigned visibility_instances_srv = lights_srv + (134U - 116U);
constexpr unsigned visibility_buffer_srv = lights_srv + (135U - 116U);
constexpr unsigned opaque_radiance_srv = lights_srv + (136U - 116U);
constexpr unsigned composited_radiance_srv = lights_srv + (137U - 116U);
constexpr unsigned primary_instances_srv = lights_srv + (138U - 116U);
constexpr unsigned primary_material_srv = lights_srv + (139U - 116U);
constexpr unsigned primary_uv_srv = lights_srv + (140U - 116U);
constexpr unsigned primary_coat_srv = lights_srv + (141U - 116U);
constexpr unsigned primary_depth_srv = lights_srv + (142U - 116U);
constexpr unsigned primary_normal_srv = lights_srv + (143U - 116U);
constexpr unsigned material_bindings_srv = lights_srv + (144U - 116U);
constexpr unsigned primary_vertex_modulation_srv = lights_srv + (145U - 116U);
constexpr unsigned advanced_materials_srv = lights_srv + (146U - 116U);
constexpr unsigned deformed_vertices_srv = lights_srv + (147U - 116U);
constexpr unsigned deformed_attributes_srv = lights_srv + (148U - 116U);
constexpr unsigned deformed_nodes_srv = lights_srv + (149U - 116U);
constexpr unsigned split_vertices_srv = lights_srv + (150U - 116U);
constexpr unsigned split_attributes_srv = lights_srv + (151U - 116U);
constexpr unsigned receiver_lights_srv = lights_srv + (152U - 116U);
constexpr unsigned local_shadow_mask_srv = lights_srv + (153U - 116U);
constexpr unsigned environment_ggx_srv = lights_srv + (154U - 116U);
constexpr unsigned environment_filter_srv = lights_srv + (155U - 116U);
constexpr unsigned indexed_ray_geometry_srv = lights_srv + (156U - 116U);
constexpr unsigned scene_table_size = 157U - 116U;
constexpr unsigned surface_instances_root = 7;
constexpr unsigned primitive_base_root = surface_instances_root + 1;
constexpr unsigned ray_diagnostics_root = primitive_base_root + 1;
constexpr unsigned path_color_srv = lights_srv + scene_table_size;
constexpr unsigned path_output_uav = path_color_srv + 2;
constexpr unsigned path_preview_uav = path_output_uav + 2;
constexpr unsigned temporal_color_srv = path_preview_uav + 1;
constexpr unsigned path_output_root = 7;
constexpr unsigned path_region_root = 8;
constexpr unsigned path_counter_root = 9;
constexpr unsigned path_work_root = 10;
constexpr unsigned path_queue_root = 11;
constexpr unsigned path_arguments_root = 12;
constexpr unsigned path_interaction_root = 13;
constexpr unsigned path_iteration_root = 14;
constexpr unsigned temporal_depth_srv = temporal_color_srv + 2;
constexpr unsigned path_denoise_srv = temporal_depth_srv + 2;
constexpr unsigned screen_diffuse_response_srv = path_denoise_srv + 2;
constexpr unsigned fsr_output_srv = screen_diffuse_response_srv + 1;
constexpr unsigned eye_adaptation_srv = fsr_output_srv + 1;
constexpr unsigned path_data_srv = eye_adaptation_srv + 1;
constexpr unsigned path_phase_srv = path_data_srv + 1;
constexpr unsigned specular_response_srv = path_phase_srv + 1;
constexpr unsigned reflection_source_srv = specular_response_srv + 1;
constexpr unsigned atmosphere_srv = reflection_source_srv + 1;
constexpr unsigned cluster_preview_srv = atmosphere_srv + 3;
constexpr unsigned material_texture_srv = cluster_preview_srv + 1;
// Two raw views per independently addressed static stream. Material
// descriptors retain their existing indices in every frame-slot heap.
constexpr unsigned geometry_descriptor_count = 16384;
constexpr unsigned ray_geometry_descriptor_count = 16384;
constexpr unsigned pass_constant_count = 16;

constexpr bool diffuse_inputs(FrameOptions const& frame) { return frame.uses_screen_diffuse() || frame.diffuse_view(); }

// Only screen reflections that need hidden emitters require a distinct
// radiance source. It follows the specular response in the MRT layout.
constexpr unsigned diffuse_output = 1U;
constexpr unsigned specular_output = 2U;
constexpr unsigned reflection_source_output = 4U;
constexpr bool valid_receiver_outputs(unsigned outputs) { return !(outputs & reflection_source_output) || (outputs & specular_output); }
constexpr unsigned receiver_outputs(FrameOptions const& frame) {
    return (diffuse_inputs(frame) ? diffuse_output : 0U) | (frame.needs_specular_response() ? specular_output : 0U) |
           (frame.separate_reflection_source() ? reflection_source_output : 0U);
}
constexpr unsigned specular_slot(unsigned outputs) { return (outputs & diffuse_output) ? 3U : 1U; }
constexpr unsigned lighting_target_count(unsigned outputs) {
    return specular_slot(outputs) + ((outputs & specular_output) ? 1U : 0U) + ((outputs & reflection_source_output) ? 1U : 0U);
}

constexpr auto sampled_depth = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

constexpr std::array light_background{0.0F, 0.0F, 0.0F, 1.0F};
constexpr std::array occlusion_background{1.0F, 0.0F, 0.0F, 1.0F};
constexpr std::array preview_background{0.06F, 0.07F, 0.08F, 1.0F};
constexpr std::array empty_background{0.0F, 0.0F, 0.0F, 0.0F};

constexpr D3D12_CLEAR_VALUE color_clear(DXGI_FORMAT const format, std::array<float, 4U> const& color) {
    return {.Format = format, .Color = {color[0], color[1], color[2], color[3]}};
}

inline void shader_view(ID3D12Device& device, ID3D12Resource& resource, DXGI_FORMAT const format,
                        D3D12_CPU_DESCRIPTOR_HANDLE const handle) {
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{
        .Format = format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1, .PlaneSlice = 0, .ResourceMinLODClamp = 0}};
    device.CreateShaderResourceView(&resource, &view, handle);
}

inline void structured_view(ID3D12Device& device, ID3D12Resource* resource, unsigned const count, unsigned const stride,
                            D3D12_CPU_DESCRIPTOR_HANDLE const handle) {
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{
        .Format = DXGI_FORMAT_UNKNOWN,
        .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Buffer = {.FirstElement = 0, .NumElements = count, .StructureByteStride = stride, .Flags = D3D12_BUFFER_SRV_FLAG_NONE}};
    device.CreateShaderResourceView(resource, &view, handle);
}

inline void viewport(ID3D12GraphicsCommandList& list, unsigned const width, unsigned const height, unsigned const left = 0,
                     unsigned const top = 0) {
    D3D12_VIEWPORT const view{.TopLeftX = static_cast<float>(left),
                              .TopLeftY = static_cast<float>(top),
                              .Width = static_cast<float>(width),
                              .Height = static_cast<float>(height),
                              .MinDepth = 0,
                              .MaxDepth = 1};
    D3D12_RECT const     scissor{.left = static_cast<LONG>(left),
                                 .top = static_cast<LONG>(top),
                                 .right = static_cast<LONG>(left + width),
                                 .bottom = static_cast<LONG>(top + height)};
    list.RSSetViewports(1, &view);
    list.RSSetScissorRects(1, &scissor);
}
} // namespace tajs::renderer::frame_layout
