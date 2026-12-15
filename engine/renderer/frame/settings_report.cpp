#include "engine/renderer/frame/settings_report.h"

#include "engine/core/document_json.h"

namespace tajs::renderer {
namespace {
std::string_view provider_id(FrameProvider provider) {
    switch (provider) {
        case FrameProvider::Unavailable:
            return {};
        case FrameProvider::ShadowDepth:
            return "shadow_depth";
        case FrameProvider::HardShadows:
            return "hard_shadows";
        case FrameProvider::FilteredShadows:
            return "filtered_shadows";
        case FrameProvider::ContactHardeningShadows:
            return "contact_hardening_shadows";
        case FrameProvider::RayTracedShadows:
            return "ray_traced_shadows";
        case FrameProvider::NearRaysFarMapsShadows:
            return "near_rays_far_maps_shadows";
        case FrameProvider::UnoccludedLights:
            return "unoccluded_lights";
        case FrameProvider::VisibilityBufferSurfaces:
            return "visibility_buffer";
        case FrameProvider::CameraSurfaces:
            return "camera_surfaces";
        case FrameProvider::ScreenSpaceOcclusion:
            return "screen_space_occlusion";
        case FrameProvider::RayTracedOcclusion:
            return "ray_traced_occlusion";
        case FrameProvider::SurfaceLighting:
            return "surface_lighting";
        case FrameProvider::FsrUpscaling:
            return "fsr_upscaling";
        case FrameProvider::TemporalLighting:
            return "temporal_lighting";
        case FrameProvider::ScreenSpaceReflections:
            return "screen_space_reflections";
        case FrameProvider::ScreenThenRaysReflections:
            return "screen_then_rays_reflections";
        case FrameProvider::RayTracedReflections:
            return "ray_traced_reflections";
        case FrameProvider::RasterMaterial:
            return "raster_material";
        case FrameProvider::EnvironmentSpecular:
            return "environment_specular";
        case FrameProvider::EnvironmentDiffuse:
            return "environment_diffuse";
        case FrameProvider::SpecularIndirectOff:
            return "specular_indirect_off";
        case FrameProvider::DiffuseIndirectOff:
            return "diffuse_indirect_off";
        case FrameProvider::ScreenSpaceDiffuse:
            return "screen_space_diffuse";
        case FrameProvider::ScreenThenProbesDiffuse:
            return "screen_then_probes_diffuse";
        case FrameProvider::IndirectDiagnostic:
            return "indirect_diagnostic";
        case FrameProvider::DiffuseProbes:
            return "diffuse_probes";
        case FrameProvider::PathIntegration:
            return "path_integration";
        case FrameProvider::SoftwarePrimary:
            return "software_primary";
    }
    return {};
}

} // namespace

std::string_view fallback_id(FrameFallback fallback) {
    switch (fallback) {
        case FrameFallback::None:
            return {};
        case FrameFallback::RaySceneUnavailable:
            return "ray_scene_unavailable";
        case FrameFallback::RayBuildPending:
            return "ray_build_pending";
        case FrameFallback::NonTriangleRasterPrimary:
            return "non_triangle_raster_primary";
        case FrameFallback::MediumInterfacePrimary:
            return "medium_interface_primary";
        case FrameFallback::NonTriangleMediumTransport:
            return "non_triangle_medium_transport";
        case FrameFallback::UpscalerUnavailable:
            return "upscaler_unavailable";
        case FrameFallback::OrthographicUpscaling:
            return "orthographic_upscaling";
        case FrameFallback::IneligibleOcclusion:
            return "ineligible_occlusion";
        case FrameFallback::ProgressiveUpscaling:
            return "progressive_upscaling";
        case FrameFallback::NativeOutput:
            return "native_output";
        case FrameFallback::PresentationUnavailable:
            return "presentation_unavailable";
        case FrameFallback::PublishedRayLayout:
            return "published_ray_layout";
        case FrameFallback::UnsupportedGpuLayout:
            return "unsupported_gpu_layout";
        case FrameFallback::CpuNodeBuild:
            return "cpu_node_build";
        case FrameFallback::InsufficientProbeBudget:
            return "insufficient_probe_budget";
        case FrameFallback::ScreenDiffuseUnavailable:
            return "screen_diffuse_unavailable";
        case FrameFallback::SpecularResponseUnavailable:
            return "specular_response_unavailable";
        case FrameFallback::ConflictingPrimary:
            return "conflicting_primary";
        case FrameFallback::PathOwnsLighting:
            return "path_owns_lighting";
        case FrameFallback::ReferenceSampling:
            return "reference_sampling";
        case FrameFallback::ReferenceDiagnostics:
            return "reference_diagnostics";
        case FrameFallback::NonTriangleRayCoverage:
            return "non_triangle_ray_coverage";
        case FrameFallback::UnsupportedMedia:
            return "unsupported_media";
        case FrameFallback::ApproximateOpticalInterfaces:
            return "approximate_optical_interfaces";
        case FrameFallback::UnsupportedReflectionLobes:
            return "unsupported_reflection_lobes";
        case FrameFallback::ReferenceContributions:
            return "reference_contributions";
        case FrameFallback::ReferenceDenoiseBypassed:
            return "reference_denoise_bypassed";
        case FrameFallback::MeshLightNoReceiver:
            return "mesh_light_no_receiver";
        case FrameFallback::MeshLightBounceLimit:
            return "mesh_light_bounce_limit";
        case FrameFallback::RasterCullingRequired:
            return "raster_culling_required";
        case FrameFallback::DepthPyramidUnavailable:
            return "depth_pyramid_unavailable";
        case FrameFallback::ShadowCullingUnavailable:
            return "shadow_culling_unavailable";
        case FrameFallback::WaveCullingUnavailable:
            return "wave_culling_unavailable";
        case FrameFallback::MeshClustersUnavailable:
            return "mesh_clusters_unavailable";
        case FrameFallback::DepthPredictionUnsupported:
            return "depth_prediction_unsupported";
        case FrameFallback::DepthHistoryUnavailable:
            return "depth_history_unavailable";
        case FrameFallback::LightTrialUnavailable:
            return "light_trial_unavailable";
        case FrameFallback::SecondaryTrialUnavailable:
            return "secondary_trial_unavailable";
        case FrameFallback::ProposalReuseUnavailable:
            return "proposal_reuse_unavailable";
        case FrameFallback::ReflectionAllocationUnavailable:
            return "reflection_allocation_unavailable";
        case FrameFallback::SpatialLightsUnsupported:
            return "spatial_lights_unsupported";
        case FrameFallback::IndirectViewUnavailable:
            return "indirect_view_unavailable";
        case FrameFallback::InvalidProbeGrid:
            return "invalid_probe_grid";
    }
    return {};
}

std::string_view ray_geometry_id(scene::RayGeometryMode mode) {
    switch (mode) {
        case scene::RayGeometryMode::Rebuild:
            return "rebuild";
        case scene::RayGeometryMode::Refit:
            return "refit";
        case scene::RayGeometryMode::SplitDeformations:
            return "split_deformations";
    }
    return "unknown";
}

ProviderChoice const* setting_provider(FramePlan const& plan, std::string_view key) {
    if (key == "primary_visibility")
        return &plan.primary;
    if (key == "shadow_method")
        return &plan.visibility;
    if (key == "ao_method")
        return &plan.occlusion;
    if (key == "diffuse_indirect")
        return &plan.diffuse;
    if (key == "specular_indirect")
        return &plan.reflections;
    if (key == "reconstruction_method")
        return &plan.reconstruction;
    if (key == "lighting_transport" && plan.integrates_paths())
        return &plan.output_producer;
    return nullptr;
}

std::wstring_view effective_method_label(FramePlan const& plan, std::string_view key) {
    if (!plan.available())
        return L"Unavailable";
    if (key == "lighting_transport")
        return plan.integrates_paths() ? L"Path integration" : plan.transport.surface ? L"Composable lighting" : L"Inactive";
    if (plan.integrates_paths()) {
        if (key == "shadow_method")
            return plan.effective.technique == Technique::Off ? L"Off" : L"Software rays";
        if (key == "diffuse_indirect")
            return plan.transport.owner(TransportTerm::IndirectDiffuse) == "path" ? L"Path integration" : L"Off";
        if (key == "specular_indirect")
            return plan.transport.owner(TransportTerm::IndirectSpecular) == "path" ? L"Path integration" : L"Off";
    }
    if (key == "ao_method" && !plan.pass(Stage::Occlusion).required)
        return L"Off";
    if (key == "reconstruction_method" && !plan.effective.fsr_quality && !plan.effective.temporal_antialiasing)
        return L"Off";
    auto const* choice = setting_provider(plan, key);
    if (!choice || choice->requested == FrameProvider::Unavailable)
        return L"Inactive";
    return provider_label(choice->effective);
}

namespace {
using document_json::Json;
Json provider_record(ProviderChoice const& provider) {
    auto const id = [](std::string_view value) { return value.empty() ? Json(nullptr) : Json(value); };
    return {{"requested", id(provider_id(provider.requested))},
            {"effective", id(provider_id(provider.effective))},
            {"fallback", id(fallback_id(provider.fallback))}};
}

std::string frame_settings(FrameOptions const& frame, FramePlan const* resolved) {
    // Composable choices also encode lobe eligibility in path uniforms. Report
    // the integrator as the effective estimator instead of those placeholders.
    bool const              paths = resolved && resolved->integrates_paths();
    bool const              diffuse = frame.diffuse_indirect != scene::DiffuseIndirect::Off;
    bool const              specular = frame.specular_indirect != scene::SpecularIndirect::Off;
    bool const              shadows = frame.technique != Technique::Off;
    bool const              ao = resolved ? resolved->pass(Stage::Occlusion).required : frame.ambient_occlusion;
    auto const              index = [](auto value) { return static_cast<unsigned>(value); };
    std::wstring_view const output = outputs.at(index(frame.output)).file_stem;
    // Camera clipping and particle extraction are consumed before frame
    // planning. They stay in the authored record and the evaluated camera/scene.
    Json settings{{"output", std::string(output.begin(), output.end())},
                  {"primary_visibility", frame.software_primary    ? "software_ray"
                                         : frame.visibility_buffer ? "visibility_buffer"
                                                                   : "raster"},
                  {"lighting_transport", frame.path_transport ? "path" : "composable"},
                  {"shadows_enabled", shadows},
                  {"shadow_method", scene::shadow_method_names.at(index(frame.technique))},
                  {"ao_enabled", ao},
                  {"ao_method", ao ? frame.ray_ambient_occlusion ? "ray_traced" : "screen_space" : "off"},
                  {"diffuse_indirect_enabled", diffuse},
                  {"diffuse_indirect", paths && diffuse ? "path" : scene::diffuse_indirect_names.at(index(frame.diffuse_indirect))},
                  {"specular_indirect_enabled", specular},
                  {"specular_indirect", paths && specular ? "path" : scene::specular_indirect_names.at(index(frame.specular_indirect))},
                  {"reconstruction_enabled", frame.fsr_quality != 0 || frame.temporal_antialiasing},
                  {"reconstruction_method", frame.fsr_quality             ? "fsr"
                                            : frame.temporal_antialiasing ? "taa"
                                                                          : "off"},
                  {"surface_emission", frame.surface_emission},
                  {"direct_diffuse", frame.direct_diffuse},
                  {"direct_specular", frame.direct_specular},
                  {"environment_lighting", frame.environment_lighting},
                  {"visible_background", frame.visible_background},
                  {"transmission", frame.transmission},
                  {"participating_media", frame.participating_media},
                  {"exposure_ev", frame.exposure_ev},
                  {"eye_adaptation", frame.eye_adaptation},
                  {"light_half_life_s", frame.light_half_life_s},
                  {"dark_half_life_s", frame.dark_half_life_s},
                  {"low_light_desaturation", frame.low_light_desaturation},
                  {"ao_radius_m", frame.ao_radius},
                  {"ao_intensity", frame.ao_intensity},
                  {"reflection_range_m", frame.reflection_range},
                  {"shadow_filter_scale", frame.shadow_filter_scale},
                  {"shadow_ray_distance_m", frame.shadow_ray_distance_m},
                  {"paged_local_shadows", frame.paged_local_shadows},
                  {"gpu_frustum_culling", frame.gpu_frustum_culling},
                  {"gpu_occlusion_culling", frame.gpu_occlusion_culling},
                  {"gpu_shadow_culling", frame.gpu_shadow_culling},
                  {"wave_culling", frame.wave_culling},
                  {"static_mesh_lod_enabled", frame.static_mesh_lod_error_pixels > 0},
                  {"static_mesh_lod_error_pixels", frame.static_mesh_lod_error_pixels},
                  {"terrain_cell_proxies", frame.terrain_cell_proxies},
                  {"mesh_cluster_culling", frame.mesh_cluster_culling},
                  {"mesh_paging_enabled", frame.mesh_page_budget_kib > 0},
                  {"mesh_page_budget_kib", frame.mesh_page_budget_kib},
                  {"mip_streaming_enabled", frame.material_mip_upload_kib > 0},
                  {"material_mip_upload_kib", frame.material_mip_upload_kib},
                  {"path_sample_limit", frame.reference_samples},
                  {"path_continuous", frame.continuous_reference},
                  {"path_max_bounces", frame.reference_bounces},
                  {"path_samples_per_frame", frame.reference_samples_per_frame},
                  {"path_denoise", frame.reference_denoise},
                  {"mesh_light_sampling", frame.mesh_light_sampling},
                  {"spectral_absorption", frame.spectral_absorption},
                  {"direct_light_sampling", scene::direct_light_sampling_names.at(static_cast<unsigned>(frame.direct_light_sampling))},
                  {"ssil_radius_m", frame.ssil_radius},
                  {"ssil_strength", frame.ssil_strength},
                  {"probe_spacing_m", frame.probe_spacing},
                  {"probe_radius_m", frame.probe_radius},
                  {"probe_strength", frame.probe_strength},
                  {"probe_updates_per_frame", frame.probe_updates_per_frame},
                  {"fsr_fallback", frame.fsr_quality && frame.temporal_antialiasing ? "taa" : "none"},
                  {"fsr_quality", frame.fsr_quality > 0 && frame.fsr_quality <= scene::fsr_quality_names.size()
                                      ? Json(scene::fsr_quality_names.at(frame.fsr_quality - 1))
                                      : Json(nullptr)},
                  {"fsr_sharpening_enabled", frame.fsr_quality && frame.fsr_sharpness > 0},
                  {"fsr_sharpness", frame.fsr_sharpness},
                  {"frame_generation", frame.frame_generation},
                  {"path_adaptive_budget", frame.path_phase_target_ms > 0},
                  {"path_phase_target_ms", frame.path_phase_target_ms},
                  {"geometry_detail", scene::render_quality_names.at(static_cast<unsigned>(frame.geometry_detail))},
                  {"shadow_updates", scene::render_quality_names.at(static_cast<unsigned>(frame.shadow_updates))},
                  {"indirect_work", scene::render_quality_names.at(static_cast<unsigned>(frame.indirect_work))},
                  {"shadow_update_budget", frame.shadow_update_budget},
                  {"indirect_ray_budget", frame.indirect_ray_budget},
                  {"directional_shadow_pages", frame.directional_shadow_pages},
                  {"descriptor_binding", frame.descriptor_binding == scene::DescriptorBinding::Bounded ? "bounded" : "automatic"},
                  {"ray_geometry_mode", ray_geometry_id(frame.ray_geometry_mode)},
                  {"ray_build_method", scene::ray_build_names.at(static_cast<unsigned>(frame.ray_build.build))},
                  {"ray_instance_builder", scene::ray_build_names.at(static_cast<unsigned>(frame.ray_build.instance_build))},
                  {"ray_instance_rebuild_enabled", frame.ray_build.instance_rebuild_percent != 0},
                  {"ray_instance_rebuild_percent", frame.ray_build.instance_rebuild_percent},
                  {"split_ray_triangles", frame.ray_build.split_triangles},
                  {"gpu_binary_bvh", frame.ray_build.gpu_binary},
                  {"ray_traversal", scene::ray_traversal_names.at(static_cast<unsigned>(frame.ray_build.traversal))},
                  {"async_software_blas", frame.ray_build.asynchronous}};
    if (resolved) {
        if (!resolved->available())
            return "null";
        if (!resolved->transport.surface && !paths)
            settings["lighting_transport"] = nullptr;
        if (!resolved->pass(Stage::Surface).required && !paths)
            settings["primary_visibility"] = nullptr;
        if (!resolved->pass(Stage::Reflections).required)
            settings["reflection_range_m"] = nullptr;
        if (!resolved->uses_probes)
            for (auto key : {"probe_spacing_m", "probe_radius_m", "probe_strength", "probe_updates_per_frame"})
                settings[key] = nullptr;
        if (!frame.uses_screen_diffuse())
            for (auto key : {"ssil_radius_m", "ssil_strength"})
                settings[key] = nullptr;
        if (resolved->visibility.effective != FrameProvider::NearRaysFarMapsShadows)
            settings["shadow_ray_distance_m"] = nullptr;
        if (!ao)
            for (auto key : {"ao_radius_m", "ao_intensity"})
                settings[key] = nullptr;
        settings["fsr_fallback"] = nullptr;
        if (!frame.fsr_quality || !frame.fsr_sharpness)
            settings["fsr_sharpness"] = nullptr;
        if (resolved->visibility.effective != FrameProvider::NearRaysFarMapsShadows &&
            resolved->visibility.effective != FrameProvider::FilteredShadows &&
            resolved->visibility.effective != FrameProvider::ContactHardeningShadows)
            settings["shadow_filter_scale"] = nullptr;
        if (!paths)
            for (auto key : {"path_sample_limit", "path_continuous", "path_max_bounces", "path_samples_per_frame", "path_phase_target_ms",
                             "direct_light_sampling"})
                settings[key] = nullptr;
    }
    return settings.dump();
}

} // namespace

FrameSettingsReport settings_report(FramePlan const& plan) {
    FrameSettingsReport report;
    if (auto const& authored = plan.requested.intent) {
        report.authored = scene::encode_render_settings(*authored);
        auto inactive = Json::object();
        for (auto const& definition : scene::render_setting_schema()) {
            auto const reason = scene::render_setting_inactive_reason(*authored, definition.key);
            if (!reason.empty())
                inactive[definition.key] = reason;
        }
        report.inactive = inactive.dump();
    }
    report.requested = frame_settings(plan.requested, nullptr);
    report.effective = frame_settings(plan.effective, &plan);
    report.providers = Json{{"output", provider_record(plan.output_producer)},
                            {"visibility", provider_record(plan.visibility)},
                            {"occlusion", provider_record(plan.occlusion)},
                            {"reflections", provider_record(plan.reflections)},
                            {"diffuse", provider_record(plan.diffuse)},
                            {"primary", provider_record(plan.primary)},
                            {"reconstruction", provider_record(plan.reconstruction)}}
                           .dump();
    auto reasons = Json::array();
    for (auto fallback : plan.fallback_reasons())
        reasons.push_back(fallback_id(fallback));
    report.fallback_reasons = reasons.dump();
    return report;
}
} // namespace tajs::renderer
