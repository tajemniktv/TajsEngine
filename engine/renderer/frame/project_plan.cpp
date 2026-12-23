#include "engine/renderer/frame/frame_plan.h"

#include <algorithm>
#include <format>
#include <stdexcept>

namespace tajs::renderer {
scene::RenderExtraction render_extraction(scene::RenderSettings const& settings) {
    auto const publication = frame_publication(frame_options(settings));
    return {settings, settings.gpu_particle_instances && !publication.ray_scene, publication.terrain_cell_proxies};
}

std::string ProjectRenderPlan::inactive_reason(std::string_view key) const {
    using namespace scene;
    using Group = RenderSettingGroup;
    auto const& s = final.requested.intent.value();
    auto const  schema = render_setting_schema();
    auto const  entry = std::ranges::find(schema, key, &RenderSettingDefinition::key);
    if (entry == schema.end()) {
        throw std::invalid_argument(std::format("Unknown render setting '{}'.", key));
    }
    bool const            path = final.integrates_paths();
    bool const            software = final.effective.software_primary();
    bool const            camera_culling = final.executes(Stage::Culling) || final.executes(Stage::OcclusionCulling);
    bool const            shadow_maps = final.pass(Stage::Shadow).required;
    bool const            shadow_culling = final.effective.gpu_shadow_culling;
    bool const            probes = final.requested.uses_probes();
    bool const            probe_denied = final.diffuse.fallback == FrameFallback::InsufficientProbeBudget;
    bool const            reflection_rays = traces_specular(final.effective.specular_indirect);
    bool const            rays = publication.ray_scene;
    constexpr char const* composable = "Requires composable lighting.";
    bool const            gpu_limit = s.gpu_geometry && (key == "static_mesh_lod_error_pixels" || key == "mesh_page_budget_kib");
    if (!entry->enable_key.empty() && !gpu_limit) {
        auto const gate = std::ranges::find(schema, entry->enable_key, &RenderSettingDefinition::key);
        if (gate == schema.end() || gate->enable_key == key)
            throw std::logic_error("Invalid render setting dependency.");
        if (auto const reason = inactive_reason(gate->key); !reason.empty())
            return reason;
        if (!std::get<bool>(gate->get(s)))
            return std::format("Enable {}.", gate->label);
    }
    // Path transport owns only enabled terms. A disabled term still reports its switch.
    if (path && (key == "shadow_method" || key == "specular_indirect" || key == "diffuse_indirect"))
        return "Path transport traces this contribution directly.";
    // Provider-specific controls share eligibility across basic and advanced groups.
    if (key.starts_with("probe_")) {
        if (path)
            return composable;
        if (!probes)
            return "Select diffuse probes.";
        if (probe_denied)
            return "The indirect ray budget cannot cover one probe update.";
        if (key == "probe_updates_per_frame" && s.indirect_work != RenderQuality::Custom)
            return "Set Indirect work to Custom to use this limit.";
        return "";
    }
    if (key.starts_with("ssil_"))
        return path ? composable : uses_screen_diffuse(s.requested_diffuse()) ? "" : "Select screen-space diffuse lighting.";
    switch (entry->group) {
        case Group::Quality:
            if (key == "geometry_detail" && !s.gpu_geometry && !s.static_mesh_lod_enabled && !s.mesh_paging_enabled)
                return "Enable GPU detail or a CPU geometry comparison.";
            if (path && key != "geometry_detail") {
                return composable;
            }
            if (key == "shadow_updates" && !shadow_maps) {
                return "Requires shadow maps.";
            }
            if (key == "indirect_ray_budget" && s.indirect_work != RenderQuality::Custom) {
                return "Set Indirect work to Custom to use this limit.";
            }
            if ((key == "indirect_work" || key == "indirect_ray_budget") && !probes && !reflection_rays) {
                return "Select probes or software reflection rays.";
            }
            break;
        case Group::Geometry:
            if (path && s.path_fixed_lod &&
                (key == "static_mesh_lod_enabled" || key == "static_mesh_lod_error_pixels" || key == "mesh_paging_enabled" ||
                 key == "mesh_page_budget_kib"))
                return "World-space path LOD replaces camera-dependent selection.";
            if (s.gpu_geometry && (key == "mesh_cluster_culling" || key == "static_mesh_lod_enabled" || key == "mesh_paging_enabled"))
                return "GPU detail selects clustered pages and replaces CPU comparisons.";
            if (key == "gpu_geometry" || gpu_limit) {
                if (publication.requires_rays(Stage::Reference) || path)
                    return "Path transport requires stable geometry for secondary rays.";
                if (!s.gpu_frustum_culling || !final.effective.visibility_buffer())
                    return "Enable frustum culling and visibility-buffer shading.";
            }
            if (key == "mip_streaming_enabled" && rays) {
                return "Final uses software rays and requires full geometry and textures.";
            }
            if ((key == "static_mesh_lod_error_pixels" || key == "mesh_page_budget_kib") && s.geometry_detail != RenderQuality::Custom) {
                return "Set Geometry detail to Custom to use these limits.";
            }
            if (key == "terrain_cell_proxies" && path)
                return composable;
            if (software && (key == "gpu_frustum_culling" || key == "gpu_occlusion_culling" || key == "mesh_cluster_culling"))
                return "Requires hardware rasterization.";
            if (key == "gpu_occlusion_culling" && !final.consumes_occlusion_results())
                return "Two-pass visibility culling requires frustum culling and composable lighting.";
            if (!camera_culling && key == "mesh_cluster_culling")
                return "Enable camera frustum or occlusion culling.";
            break;
        case Group::Shadows:
            // Indirect path vertices and volume events can still see analytic lights.
            if (path && key == "shadows_enabled")
                return "";
            if (!final.analytic_lighting_enabled())
                return "Enable direct diffuse, direct specular or transmission.";
            if (key == "shadows_enabled" || key == "shadow_method")
                return "";
            if (path)
                return composable;
            if (key == "shadow_update_budget" && s.shadow_updates != RenderQuality::Custom) {
                return "Set Shadow updates to Custom to use this limit.";
            }
            if (key == "paged_local_shadows" && shadow_maps && (final.effective.shadow_update_budget != 0)) {
                return "A shadow update limit requires local page caching.";
            }
            if (!shadow_maps)
                return "Requires shadow maps.";
            if (key == "shadow_filter_scale" && s.shadow_filter == ShadowFilter::Hard)
                return "Requires filtered or contact-hardening maps.";
            break;
        case Group::Reflections:
            if (key == "specular_indirect_enabled" || key == "specular_indirect")
                return "";
            if (path)
                return composable;
            if (key == "reflection_range_m" && !uses_scene_reflections(s.specular_indirect))
                return "Select a scene reflection method.";
            break;
        case Group::AmbientOcclusion:
            if (path)
                return composable;
            if (!s.environment_lighting)
                return "Enable environment lighting.";
            if (final.diffuse.effective != FrameProvider::EnvironmentDiffuse) {
                return "Applies to environment diffuse, including probe fallback.";
            }
            break;
        case Group::GlobalIllumination:
        case Group::Lighting:
            break;
        case Group::PathReference:
            if (key == "reference_progressive_preview" && s.reference_complete_updates)
                return "Turn off Present complete samples to display partial progress.";
            if (key == "reference_mesh_light_sampling" && s.reference_max_bounces < 2)
                return "Requires at least two reference bounces.";
            break;
        case Group::PathTransport:
            if (!path)
                return "Requires path lighting.";
            if (key == "path_progressive_preview" && s.path_complete_updates)
                return "Turn off Present complete samples to display partial progress.";
            if (key == "mesh_light_sampling" && final.effective.reference_bounces < 2)
                return "Requires at least two bounces.";
            if ((key == "path_sample_limit" || key == "path_restart_at_target") && s.path_continuous)
                return "Continuous mode ignores the target in live views.";
            break;
        case Group::Reconstruction:
        case Group::Presentation:
            if (path)
                return composable;
            if (key.starts_with("fsr_") && s.reconstruction_method != ReconstructionMethod::Fsr)
                return "Select FSR reconstruction.";
            break;
        case Group::Display:
            break;
        case Group::Implementation:
            if (key == "depth_prediction")
                return camera_culling && !path && !software ? "" : "Requires GPU frustum culling in composable raster lighting.";
            if (key == "light_selection")
                return final.analytic_lighting_enabled() ? "" : "Enable direct lighting.";
            if (key == "split_material_resolve")
                return !path && !software ? "" : "Requires composable raster lighting.";
            if (key == "reproject_light_proposals")
                return path && !software && s.direct_light_sampling == DirectLightSampling::ReservoirReuse
                           ? ""
                           : "Requires raster-assisted path lighting with reservoir reuse.";
            if (key.starts_with("secondary_")) {
                if (path || (!probes && !reflection_rays))
                    return "Enable diffuse probes or ray-traced reflections in composable lighting.";
                if (key == "secondary_reduce_normals" && !probes)
                    return "Requires diffuse probes.";
                if (key == "secondary_entries" && probes && s.secondary_reduce_normals)
                    return "Reduced probe normals disable reuse.";
                return {};
            }
            if (key == "gpu_particle_instances") {
                return rays ? "Software rays require full particle geometry." : "";
            }
            if (key == "wave_culling") {
                return camera_culling || shadow_culling ? "" : "Enable GPU camera or shadow culling.";
            }
            if (key == "spectral_absorption") {
                if (!path)
                    return "Requires path lighting.";
                return s.participating_media ? "" : "Enable participating media.";
            }
            if (!rays)
                return "Select a software ray effect or path lighting.";
            if (key == "async_software_blas" && (path || software))
                return "Primary and path rays need complete geometry.";
            if (key == "gpu_binary_bvh" && !supports_gpu_build(s.ray_traversal)) {
                return "Select Binary or Compressed BVH8 to build nodes on the GPU.";
            }
            break;
        case Group::Camera:
            break;
    }
    return {};
}
} // namespace tajs::renderer
