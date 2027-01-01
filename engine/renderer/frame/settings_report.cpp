#include "engine/renderer/frame/settings_report.h"

#include "engine/core/document_json.h"

namespace tajs::renderer {
namespace {
// The primary can fall back independently of the transport method. This
// describes its policy, whether or not a particular hit has a map.
struct SamplingPolicy {
    std::string_view  id;
    std::wstring_view label;
};

SamplingPolicy primary_sampling(FramePlan const& plan) {
    if (plan.primary.effective == FrameProvider::HardwareRaster) {
        return {"raster_gradients", L"Raster gradients"};
    }
    if (plan.primary.effective == FrameProvider::SoftwarePrimary) {
        return {"resident_base_mip", L"Resident base mip · no ray gradients"};
    }
    return {"inactive", L"Inactive"};
}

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
        case FrameProvider::UnoccludedLights:
            return "unoccluded_lights";
        case FrameProvider::VisibilityBufferSurfaces:
            return "visibility_buffer";
        case FrameProvider::HardwareRaster:
            return "raster";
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
        case FrameProvider::RayTracedReflections:
            return "ray_traced_reflections";
        case FrameProvider::MaterialPreview:
            return "material_preview";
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
        case FrameFallback::TriangleVisibilityRequired:
            return "triangle_visibility_required";
        case FrameFallback::TriangleMeshRequired:
            return "triangle_mesh_required";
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
        case FrameFallback::PathUpscaling:
            return "path_upscaling";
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
        case FrameFallback::VisibilityBudget:
            return "visibility_budget";
        case FrameFallback::VisibilityAddressLimit:
            return "visibility_address_limit";
        case FrameFallback::InsufficientProbeBudget:
            return "insufficient_probe_budget";
        case FrameFallback::ScreenDiffuseUnavailable:
            return "screen_diffuse_unavailable";
        case FrameFallback::SpecularResponseUnavailable:
            return "specular_response_unavailable";
        case FrameFallback::ProbeAtlasUnavailable:
            return "probe_atlas_unavailable";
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
        case FrameFallback::DirectionalPagesUnavailable:
            return "directional_pages_unavailable";
        case FrameFallback::WaveCullingUnavailable:
            return "wave_culling_unavailable";
        case FrameFallback::MeshClustersUnavailable:
            return "mesh_clusters_unavailable";
        case FrameFallback::DepthPredictionUnsupported:
            return "depth_prediction_unsupported";
        case FrameFallback::DepthHistoryUnavailable:
            return "depth_history_unavailable";
        case FrameFallback::LightSelectionUnavailable:
            return "light_selection_unavailable";
        case FrameFallback::SplitMaterialUnavailable:
            return "split_material_resolve_unavailable";
        case FrameFallback::SplitMaterialLayoutUnavailable:
            return "split_material_layout_unavailable";
        case FrameFallback::SplitMaterialStorageUnavailable:
            return "split_material_storage_unavailable";
        case FrameFallback::SecondaryHitsUnavailable:
            return "secondary_hits_unavailable";
        case FrameFallback::ProposalReuseUnavailable:
            return "proposal_reuse_unavailable";
        case FrameFallback::SpatialLightsUnsupported:
            return "spatial_lights_unsupported";
        case FrameFallback::LightSlotUnavailable:
            return "light_slot_unavailable";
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
        return &plan.specular;
    if (key == "reconstruction_method")
        return &plan.reconstruction;
    if (key == "lighting_transport" && plan.integrates_paths())
        return &plan.output_producer;
    return nullptr;
}

MaterialMipPinLabel material_mip_pin_label(MaterialMipPin pin) {
    switch (pin) {
        case MaterialMipPin::ViewPolicy:
            return {"view_policy", L"view policy"};
        case MaterialMipPin::CompleteTail:
            return {"complete_tail", L"already complete"};
        case MaterialMipPin::Binding:
            return {"binding", L"other material uses"};
        case MaterialMipPin::LinearColor:
            return {"linear_base_color", L"linear base color"};
        case MaterialMipPin::SrgbData:
            return {"srgb_data", L"sRGB data maps"};
        case MaterialMipPin::Hdr:
            return {"hdr", L"HDR maps"};
        case MaterialMipPin::BaseSampler:
            return {"base_sampler", L"base-only sampler"};
        case MaterialMipPin::NoMipmaps:
            return {"no_mipmaps", L"no mipmaps"};
        case MaterialMipPin::Coverage:
            return {"coverage", L"alpha coverage"};
        case MaterialMipPin::None:
        case MaterialMipPin::Count:
            return {};
    }
    return {};
}

MaterialMipPolicy material_mip_policy(FramePlan const& plan) {
    if (!plan.requested.material_mip_upload_kib) {
        return {"disabled", L"Full textures · streaming off"};
    }
    if (!plan.availability.interactive_materials) {
        return {"fixed_publication", L"Full textures · fixed publication"};
    }
    if (plan.effective.material_mip_upload_kib) {
        return {"projected", L"Projected camera detail"};
    }
    if (plan.full_material_reader) {
        return {"ray_shading", L"Full textures · shaded rays", plan.full_material_reader};
    }
    return {"diagnostic", L"Full textures · diagnostic view"};
}

std::wstring_view effective_method_label(FramePlan const& plan, std::string_view key) {
    if (!plan.available())
        return L"Unavailable";
    if (key == "primary_material_sampling") {
        return primary_sampling(plan).label;
    }
    if (key == "mip_streaming_enabled") {
        return material_mip_policy(plan).label;
    }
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

Json ray_settings(scene::RayGeometryMode geometry, scene::RayBuildSettings const& build) {
    return {{"ray_geometry_mode", ray_geometry_id(geometry)},
            {"ray_build_method", scene::ray_build_names.at(static_cast<unsigned>(build.build))},
            {"ray_instance_builder", scene::ray_build_names.at(static_cast<unsigned>(build.instance_build))},
            {"ray_instance_rebuild_enabled", build.instance_rebuild_percent != 0},
            {"ray_instance_rebuild_percent", build.instance_rebuild_percent},
            {"split_ray_triangles", build.split_triangles},
            {"gpu_binary_bvh", build.gpu_binary},
            {"ray_traversal", scene::ray_traversal_names.at(static_cast<unsigned>(build.traversal))},
            {"async_software_blas", build.asynchronous}};
}

void report_capabilities(FrameSettingsReport& report, FramePlan const& plan) {
    // Keep unavailable resources distinct from a supported allocation that
    // was denied this frame. Cache hits are recorded on individual passes.
    auto const& inputs = plan.capabilities;
    auto        resources = Json::object();
    auto        denied = Json::array();
    auto const  resource = [&](char const* name, bool FrameAvailability::* supported) {
        resources[name] = inputs.*supported;
        if (inputs.*supported && !(plan.availability.*supported)) {
            denied.push_back(name);
        }
    };
    resource("shadow_culling", &FrameAvailability::shadow_culling_supported);
    resource("directional_pages", &FrameAvailability::directional_pages_supported);
    resource("depth_pyramid", &FrameAvailability::depth_pyramid_supported);
    resource("screen_diffuse", &FrameAvailability::screen_diffuse_supported);
    resource("specular_response", &FrameAvailability::specular_response_supported);
    resource("receiver_lists", &FrameAvailability::receiver_lists_supported);
    resource("local_shadow_mask", &FrameAvailability::local_shadow_mask_supported);
    resource("split_material", &FrameAvailability::split_material_supported);
    resource("secondary", &FrameAvailability::secondary_supported);
    resource("probe_atlas", &FrameAvailability::probe_atlas_supported);
    report.denied_resources = denied.dump();
    report.capabilities =
        Json{{"resources", std::move(resources)},
             {"light_slots", inputs.light_slots ? Json(*inputs.light_slots) : Json(nullptr)},
             {"wave_operations", inputs.wave_operations},
             {"fsr_available", inputs.fsr_available},
             {"presentation_supported", plan.requested.presentation_supported},
             {"presentation_inputs", inputs.presentation_inputs},
             {"interactive_materials", inputs.interactive_materials},
             {"perspective_camera", inputs.perspective_camera},
             {"ray_scene", inputs.ray_scene == RaySceneStatus::Unavailable ? "unavailable"
                           : inputs.ray_scene == RaySceneStatus::Empty     ? "empty"
                                                                           : "populated"},
             {"ray_layout",
              inputs.ray_scene == RaySceneStatus::Unavailable ? Json(nullptr) : ray_settings(inputs.ray_geometry_mode, inputs.ray_build)},
             {"ray_build_pending", inputs.ray_build_pending},
             {"ray_counters", inputs.ray_counters},
             {"has_instances", inputs.has_instances},
             {"has_local_shadow_views", inputs.has_local_shadow_views},
             {"has_local_shadow_lights", inputs.has_local_shadow_lights},
             {"has_shadow_casting_sun", inputs.has_shadow_casting_sun},
             {"has_receiver_sources", inputs.has_receiver_sources},
             {"has_view_layers", inputs.has_view_layers},
             {"has_nontriangles", inputs.has_nontriangles},
             {"has_medium_interfaces", inputs.has_medium_interfaces},
             {"has_complex_path_transport", inputs.has_complex_path_transport},
             {"has_thin_path_transport", inputs.has_thin_path_transport},
             {"has_back_transmission", inputs.has_back_transmission},
             {"has_explicit_optical_interfaces", inputs.has_explicit_optical_interfaces},
             {"has_unsupported_reflection_lobes", inputs.has_unsupported_reflection_lobes},
             {"needs_extended_material", inputs.needs_extended_material},
             {"compact_material_selected", plan.compact_material},
             {"procedural_sky", inputs.procedural_sky}}
            .dump();
}

Json frame_settings(FrameOptions const& frame, FramePlan const* resolved) {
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
    static constexpr std::array prediction_names{"off", "enabled", "measure", "ordered_prefix"};
    static constexpr std::array light_selections{"none", "receiver_clusters", "uniform_all_hits", "world_all_hits"};
    Json settings{{"output", std::string(output.begin(), output.end())},
                  {"indirect_view", indirect_view_names.at(index(frame.indirect_debug))},
                  {"normal_filter", normal_filter_names.at(index(frame.normal_comparison.filter))},
                  {"relief", relief_names.at(index(frame.normal_comparison.relief))},
                  {"hemisphere_correction", hemisphere_names.at(index(frame.normal_comparison.hemisphere))},
                  {"debug_light", frame.output == Output::ShadowVisibility || frame.indirect_debug == IndirectDebug::ShadowVisibility
                                      ? Json(frame.debug_light)
                                      : Json(nullptr)},
                  {"shadow_receiver",
                   frame.shadow_receiver
                       ? Json{{"x", frame.shadow_receiver->x}, {"y", frame.shadow_receiver->y}, {"light", frame.shadow_receiver->light}}
                       : Json(nullptr)},
                  {"depth_prediction", prediction_names.at(index(frame.depth_prediction))},
                  {"light_selection", light_selections.at(index(frame.light_selection))},
                  {"split_material_resolve", frame.split_material_resolve},
                  {"secondary_hits", frame.secondary.active()},
                  {"secondary_entries", frame.secondary.entries},
                  {"secondary_measure", frame.secondary.measure},
                  {"secondary_reduce_normals", frame.secondary.reduce_normals},
                  {"reproject_light_proposals", frame.reproject_light_proposals},
                  {"primary_visibility", frame.software_primary() ? "software_ray" : "raster"},
                  {"lighting_transport", frame.path_transport ? "path" : "composable"},
                  {"shadows_enabled", shadows},
                  {"shadow_method", shadows ? scene::shadow_source_names.at(index(scene::shadow_source(frame.technique))) : "off"},
                  {"shadow_filter", maps_shadows(frame.technique)
                                        ? Json(scene::shadow_filter_names.at(index(scene::shadow_filter_for(frame.technique))))
                                        : Json(nullptr)},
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
                  {"ray_ao_sample_mask", frame.ray_ao_sample_mask},
                  {"reflection_range_m", frame.reflection_range},
                  {"shadow_filter_scale", frame.shadow_filter_scale},
                  {"paged_local_shadows", frame.paged_local_shadows},
                  {"gpu_frustum_culling", frame.gpu_frustum_culling},
                  {"gpu_occlusion_culling", frame.gpu_occlusion_culling},
                  {"gpu_shadow_culling", frame.gpu_shadow_culling},
                  {"wave_culling", frame.wave_culling},
                  {"path_fixed_lod", frame.path_mesh_error_m > 0},
                  {"path_mesh_error_m", frame.path_mesh_error_m},
                  {"static_mesh_lod_enabled", frame.static_mesh_lod_error_pixels > 0},
                  {"static_mesh_lod_error_pixels", frame.static_mesh_lod_error_pixels},
                  {"terrain_cell_proxies", frame.terrain_cell_proxies},
                  {"mesh_cluster_culling", frame.mesh_cluster_culling},
                  {"gpu_geometry", frame.gpu_geometry},
                  {"mesh_paging_enabled", frame.mesh_page_budget_kib > 0},
                  {"mesh_page_budget_kib", frame.mesh_page_budget_kib},
                  {"recover_mesh_detail", frame.recover_mesh_detail},
                  {"mip_streaming_enabled", frame.material_mip_upload_kib > 0},
                  {"material_mip_upload_kib", frame.material_mip_upload_kib},
                  {"material_cpu_budget_mib", frame.material_cpu_budget_mib},
                  {"material_gpu_budget_mib", frame.material_gpu_budget_mib},
                  {"path_sample_limit", frame.reference_samples},
                  {"path_continuous", frame.continuous_reference},
                  {"path_max_bounces", frame.reference_bounces},
                  {"path_roulette_start", frame.path_roulette_start},
                  {"path_roulette_min", frame.path_roulette_min},
                  {"path_roulette_max", frame.path_roulette_max},
                  {"path_uniform_tlas", frame.path_uniform_tlas},
                  {"path_seed", frame.path_seed},
                  {"path_width", frame.path_width},
                  {"path_height", frame.path_height},
                  {"path_scale", frame.path_scale},
                  {"path_restart_at_target", frame.path_restart_at_target},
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
                  {"path_wavefront", frame.path_wavefront},
                  {"geometry_detail", scene::render_quality_names.at(static_cast<unsigned>(frame.geometry_detail))},
                  {"shadow_updates", scene::render_quality_names.at(static_cast<unsigned>(frame.shadow_updates))},
                  {"indirect_work", scene::render_quality_names.at(static_cast<unsigned>(frame.indirect_work))},
                  {"shadow_update_budget", frame.shadow_update_budget},
                  {"indirect_ray_budget", frame.indirect_ray_budget},
                  {"directional_shadow_pages", frame.directional_shadow_pages}};
    settings.update(ray_settings(frame.ray_geometry_mode, frame.ray_build));
    // The integrator has one set of execution values. Attribute them to the
    // selected sampling controls without duplicating them under the other mode.
    auto const sampling = [&](char const* interactive, char const* reference) {
        settings[reference] = nullptr;
        if (frame.output == Output::PathReference)
            settings[reference].swap(settings[interactive]);
    };
    sampling("path_sample_limit", "reference_sample_limit");
    sampling("path_wavefront", "reference_wavefront");
    sampling("path_continuous", "reference_continuous");
    sampling("path_roulette_start", "reference_roulette_start");
    sampling("path_roulette_min", "reference_roulette_min");
    sampling("path_roulette_max", "reference_roulette_max");
    sampling("path_uniform_tlas", "reference_uniform_tlas");
    sampling("path_seed", "reference_seed");
    sampling("path_max_bounces", "reference_max_bounces");
    sampling("path_samples_per_frame", "reference_samples_per_frame");
    sampling("mesh_light_sampling", "reference_mesh_light_sampling");
    if (resolved) {
        if (!resolved->available())
            return nullptr;
        if (maps_shadows(resolved->effective.technique)) {
            settings["shadow_atlas_unmapped_rows"] = resolved->shadow_work.unmapped_rows;
            settings["shadow_atlas_shared_rows"] = resolved->shadow_work.shared_rows;
        }
        // Shared raster path guides and subsequent ray evaluations can differ.
        settings["primary_material_sampling"] = primary_sampling(*resolved).id;
        settings["material_sampling_policy"] = {{"raster_surface", "gradients"},
                                                {"traced_surface", "resident_base_mip"},
                                                {"traced_surface_reason", "no_ray_gradients"},
                                                {"coverage", "resident_base_mip"}};
        settings["material_resolve"] = paths ? (resolved->path_uses_surface() ? "shared_surface_path" : "ray_path")
                                       : !resolved->executes(Stage::Lighting) ? "inactive"
                                       : frame.software_primary()             ? "shared_ray_surface"
                                       : frame.split_material_resolve         ? "split"
                                                                              : "fused";
        if (!resolved->transport.surface && !paths)
            settings["lighting_transport"] = nullptr;
        if (resolved->primary.effective == FrameProvider::Unavailable && !paths)
            settings["primary_visibility"] = nullptr;
        if (!resolved->pass(Stage::Reflections).required)
            settings["reflection_range_m"] = nullptr;
        if (!resolved->uses_probes)
            for (auto key : {"probe_spacing_m", "probe_radius_m", "probe_strength", "probe_updates_per_frame"})
                settings[key] = nullptr;
        if (!frame.uses_screen_diffuse())
            for (auto key : {"ssil_radius_m", "ssil_strength"})
                settings[key] = nullptr;
        if (!ao || !frame.ray_ambient_occlusion)
            settings["ray_ao_sample_mask"] = nullptr;
        if (!ao)
            for (auto key : {"ao_radius_m", "ao_intensity"})
                settings[key] = nullptr;
        settings["fsr_fallback"] = nullptr;
        if (!frame.fsr_quality || !frame.fsr_sharpness)
            settings["fsr_sharpness"] = nullptr;
        if (resolved->visibility.effective != FrameProvider::FilteredShadows &&
            resolved->visibility.effective != FrameProvider::ContactHardeningShadows)
            settings["shadow_filter_scale"] = nullptr;
        if (!paths)
            for (auto key : {"path_roulette_start", "path_roulette_min", "path_roulette_max", "path_uniform_tlas", "path_sample_limit",
                             "path_continuous", "path_max_bounces", "path_samples_per_frame", "path_wavefront", "direct_light_sampling"})
                settings[key] = nullptr;
    }
    return settings;
}

} // namespace

FrameSettingsReport settings_report(FramePlan const& plan) {
    FrameSettingsReport report;
    auto const          requested = frame_settings(plan.requested, nullptr);
    if (auto const& authored = plan.requested.intent) {
        report.authored = scene::encode_render_settings(*authored);
        // Compare projected values so disabled or retained choices are never
        // mistaken for host overrides. Admission cannot change this delta.
        ProjectRenderPlan const project(*authored);
        auto                    baseline = frame_settings(project.final.requested, nullptr);
        if (plan.requested.output == Output::PathReference) {
            auto projected = project.final.requested;
            select_frame_output(projected, Output::PathReference);
            auto const ordinary_output = baseline.at("output");
            baseline = frame_settings(projected, nullptr);
            baseline["output"] = ordinary_output;
        }
        auto overrides = Json::object();
        for (auto const& [key, value] : requested.items()) {
            if (value != baseline.at(key)) {
                overrides[key] = value;
            }
        }
        report.view_overrides = overrides.dump();
        auto inactive = Json::object();
        for (auto const& definition : scene::render_setting_schema()) {
            if (plan.requested.output == Output::PathReference &&
                (definition.key.starts_with("secondary_") || definition.key == "light_selection" ||
                 definition.key == "split_material_resolve" || definition.key == "reproject_light_proposals" ||
                 definition.key == "depth_prediction")) {
                inactive[definition.key] = "Path Reference excludes interactive optimizations.";
                continue;
            }
            if (plan.requested.output == Output::PathReference && definition.group == scene::RenderSettingGroup::PathTransport) {
                inactive[definition.key] = "Path Reference uses independent sampling and raw native output.";
                continue;
            }
            auto const reason = project.inactive_reason(definition.key);
            if (!reason.empty())
                inactive[definition.key] = reason;
        }
        if (plan.consumes_occlusion_results() && plan.effective.visibility_buffer())
            inactive.erase("gpu_occlusion_culling");
        report.inactive = inactive.dump();
    }
    report.requested = requested.dump();
    report_capabilities(report, plan);
    report.effective = frame_settings(plan.effective, &plan).dump();
    auto output = provider_record(plan.output_producer);
    if (plan.available() && plan.capabilities.has_view_layers && primary_surface_output(plan.effective.output) &&
        !plan.executes(Stage::ViewLayers))
        output["excluded_surfaces"] = "view_layers";
    report.providers = Json{{"output", output},
                            {"visibility", provider_record(plan.visibility)},
                            {"occlusion", provider_record(plan.occlusion)},
                            {"specular", provider_record(plan.specular)},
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
