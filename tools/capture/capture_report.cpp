#include "tools/capture/capture.h"

#include <array>
#include <cmath>
#include <format>
#include <ostream>
#include <string>
#include <string_view>

namespace tajs::capture {
namespace {
using namespace renderer;

std::string json_string(std::string_view text) {
    std::string result = "\"";
    for (const unsigned char byte : text) {
        if (byte == '"' || byte == '\\') {
            result += '\\';
        }
        if (byte < 0x20) {
            result += std::format("\\u{:04x}", byte);
        } else {
            result += static_cast<char>(byte);
        }
    }
    result += '"';
    return result;
}

std::string json_path(const std::filesystem::path& path) {
    if (path.empty()) {
        return "null";
    }
    const auto utf8 = path.generic_u8string();
    return json_string({reinterpret_cast<const char*>(utf8.data()), utf8.size()});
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
        case FrameProvider::HybridShadows:
            return "hybrid_shadows";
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
        case FrameProvider::HybridReflections:
            return "hybrid_reflections";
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
        case FrameProvider::CoordinatedDiffuse:
            return "coordinated_diffuse";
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

std::string json_provider(const ProviderChoice& provider) {
    const auto identifier = [](std::string_view value) { return value.empty() ? "null" : json_string(value); };
    return std::format("{{\"requested\": {}, \"effective\": {}, \"fallback\": {}}}", identifier(provider_id(provider.requested)),
                       identifier(provider_id(provider.effective)), identifier(fallback_id(provider.fallback)));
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

std::string shadow_reason(ShadowReceiverResult const& result, FramePlan const& plan) {
    auto const& sample = result.sample;
    if (result.source == ReceiverSource::Background) {
        return "\"no_receiver\"";
    }
    if (result.source == ReceiverSource::Ambiguous) {
        return "\"multiple_fragments\"";
    }
    switch (sample.selection) {
        case ReceiverSelection::Unlit:
            return "\"unlit\"";
        case ReceiverSelection::NoContribution:
            return "\"no_light_response\"";
        case ReceiverSelection::Disabled:
            return "\"shadows_disabled\"";
        case ReceiverSelection::BackFacing:
            return "\"back_facing\"";
        case ReceiverSelection::Suppressed:
            return "\"replacement_denied\"";
        case ReceiverSelection::Evaluated:
            break;
    }
    if ((sample.flags & DeferredMap) != 0) {
        return "\"deferred_map\"";
    }
    if (result.ray_result == ReceiverOcclusion::Incomplete) {
        return "\"incomplete_geometry\"";
    }
    if (plan.visibility.fallback != FrameFallback::None) {
        return json_string(fallback_id(plan.visibility.fallback));
    }
    if (result.source == ReceiverSource::Uncovered || ((sample.flags & MapAttempted) && !(sample.flags & MapCovered))) {
        return "\"outside_map_coverage\"";
    }
    return "null";
}

void write_shadow_receiver(std::ostream& out, FrameReport const& report) {
    if (!report.shadow_receiver) {
        return;
    }
    auto const&          result = *report.shadow_receiver;
    auto const&          sample = result.sample;
    constexpr std::array sources{"background", "ambiguous", "inactive", "suppressed", "uncovered", "map", "ray", "mixed"};
    constexpr std::array occlusion{"unknown", "blocked", "clear", "incomplete"};
    auto const           participant = [](std::optional<ShadowParticipant> const& row) -> std::string {
        if (!row) {
            return "null";
        }
        return std::format("{{\"entity\": {}, \"primitive\": {}, \"page\": {}, \"lod\": {}}}", row->entity, row->primitive, row->page,
                           row->lod);
    };
    auto const vector = [](DirectX::XMFLOAT3 v) { return std::format("[{}, {}, {}]", v.x, v.y, v.z); };
    bool const map = result.source == ReceiverSource::Map || result.source == ReceiverSource::Mixed;
    bool const ray = result.source == ReceiverSource::Ray || result.source == ReceiverSource::Mixed;
    bool const tested = sample.selection == ReceiverSelection::Evaluated || sample.selection == ReceiverSelection::Suppressed;
    out << std::format("         \"shadow_receiver\": {{\"pixel\": [{}, {}], \"light_slot\": {}, \"light_entity\": {}, "
                       "\"frame\": {}, \"scene_revision\": {}, \"receiver\": {}, \"position_m\": {}, \"source\": \"{}\", "
                       "\"visibility\": {}, \"map_weight\": {}, \"ray_weight\": {}, \"fallback\": {}, "
                       "\"complete_geometry\": {}, \"caster\": {}, \"ray_result\": \"{}\", ",
                       sample.request.x, sample.request.y, sample.request.light, result.light_entity, result.frame_id,
                       result.publication.scene_revision, participant(result.receiver),
                       result.receiver ? vector(sample.position_m) : "null", sources.at(static_cast<unsigned>(result.source)),
                       result.receiver ? std::format("{}", sample.visibility) : "null", map ? 1.F - sample.ray_weight : 0.F,
                       ray ? sample.ray_weight : 0.F, shadow_reason(result, report.plan), result.complete_geometry,
                       participant(result.caster), occlusion.at(static_cast<unsigned>(result.ray_result)));
    out << "\"map\": ";
    if (tested && result.receiver && (sample.flags & MapAttempted)) {
        bool const local = sample.request.light != 0;
        out << std::format("{{\"kind\": \"{}\", \"region\": {}, \"next_weight\": {}, \"covered\": {}, \"visibility\": {}, "
                           "\"deferred\": {}, \"replacement_denied\": {}}}",
                           local                ? "local_slice"
                           : sample.region >= 4 ? "detail_page"
                                                : "cascade",
                           (map || (sample.flags & DeferredMap)) ? std::to_string(sample.region) : "null", sample.next_cascade_weight, map,
                           map ? std::format("{}", sample.map_visibility) : "null", (sample.flags & DeferredMap) != 0,
                           (sample.flags & DeniedRay) != 0);
    } else {
        out << "null";
    }
    out << ", \"ray\": ";
    if (ray) {
        out << std::format("{{\"origin_m\": {}, \"direction\": {}, \"minimum_m\": 0, \"maximum_m\": {}, \"visibility\": {}}}",
                           vector(sample.origin_m), vector(sample.direction), sample.maximum_m, (sample.flags & RayBlocked) ? 0 : 1);
    } else {
        out << "null";
    }
    out << "},\n";
}

void write_residency(std::ostream& out, FrameReport const& report) {
    auto const& pages = report.pages;
    out << std::format("         \"mesh_residency\": {{\"error_px\": {}, \"levels\": [{}, {}, {}], "
                       "\"requested\": {}, \"resident\": {}, \"retained\": {}, \"degraded\": {}, \"over_budget\": {}, "
                       "\"requested_bytes\": {}, \"resident_bytes\": {}, \"fallback_bytes\": {}, \"committed_bytes\": {}, "
                       "\"staging_bytes\": {}, \"device_peak_bytes\": {}, \"page_rows\": {}, \"uploads\": {}, "
                       "\"device_denied\": {}, \"row_denied\": {}, \"backing_denied\": {}, \"fallback\": {}, \"ranges\": [",
                       pages.target_error_pixels, pages.level_counts[0], pages.level_counts[1], pages.level_counts[2], pages.requested,
                       pages.resident, pages.retained, pages.degraded, pages.over_budget, pages.requested_bytes, pages.resident_bytes,
                       pages.fallback_bytes, pages.committed_bytes, pages.staging_bytes, pages.peak_bytes, pages.page_rows, pages.uploads,
                       pages.device_denied, pages.row_denied, pages.backing_denied, json_string(mesh_page_fallback_name(pages.fallback)));
    bool first = true;
    for (auto const& range : report.page_uploads) {
        out << std::format("{}{{\"source\": {}, \"group\": {}, \"level\": {}, \"staging_offset\": {}, \"bytes\": {}}}", first ? "" : ", ",
                           range.source, range.group, range.level, range.staging_offset, range.bytes);
        first = false;
    }
    out << "]},\n";
    auto const& mips = report.material_mips;
    out << std::format("         \"material_mips\": {{\"requested_kib\": {}, \"effective_kib\": {}, \"streamed\": {}, "
                       "\"pinned\": {}, \"requests\": {}, \"shared\": {}, \"pending\": {}, \"deferred\": {}, \"stale\": {}, "
                       "\"requested_mip\": {}, \"merged_mip\": {}, \"resident_mip\": {}, \"source_bytes\": {}, \"product_bytes\": {}, "
                       "\"uploaded_bytes\": {}, \"copied_bytes\": {}, \"resident_bytes\": {}, \"pending_bytes\": {}}},\n",
                       report.plan.requested.material_mip_upload_kib, report.plan.effective.material_mip_upload_kib, mips.streamed,
                       mips.pinned, mips.requests, mips.shared, mips.pending, mips.deferred, mips.stale, mips.requested_mip,
                       mips.merged_mip, mips.resident_mip, mips.source_bytes, mips.product_bytes, mips.uploaded_bytes, mips.copied_bytes,
                       mips.resident_bytes, mips.pending_bytes);
    auto const& atlas = report.ray_atlas_update;
    out << std::format("         \"ray_atlas_update\": {{\"action\": {}, \"reason\": {}, \"upload_bytes\": {}, \"gpu_copy_bytes\": {}, "
                       "\"capacity_bytes\": {}, \"overlap_bytes\": {}, \"retained_bytes\": {}, \"jobs\": {}}},\n",
                       json_string(ray_atlas_action_name(atlas.action)), json_string(ray_atlas_reason_name(atlas.reason)),
                       atlas.upload_bytes, atlas.gpu_copy_bytes, atlas.capacity_bytes, atlas.overlap_bytes, atlas.retained_bytes,
                       atlas.jobs);
}

void write_work_limits(std::ostream& out, FrameReport const& report) {
    auto const& plan = report.plan;
    auto const& requested = plan.requested;
    auto const& effective = plan.effective;
    auto const  name = [](scene::RenderQuality preset) { return scene::render_quality_names.at(static_cast<unsigned>(preset)); };
    auto const  reason = [](FrameFallback fallback) {
        return fallback == FrameFallback::None ? "null" : json_string(fallback_id(fallback));
    };
    out << std::format("\"work_limits\": {{\"geometry_detail\": \"{}\", \"shadow_updates\": \"{}\", \"indirect_work\": \"{}\", "
                       "\"lod_error_px\": {}, \"page_kib\": {}, \"shadow_views_per_frame\": {}, \"probe_updates_per_frame\": {}, "
                       "\"ray_layout_fallback\": {}, \"ray_builder_fallback\": {}}},\n",
                       name(requested.geometry_detail), name(requested.shadow_updates), name(requested.indirect_work),
                       effective.static_mesh_lod_error_pixels, effective.mesh_page_budget_kib, effective.shadow_update_budget,
                       effective.probe_updates_per_frame, reason(plan.ray_layout_fallback), reason(plan.ray_builder_fallback));
    out << "         \"fallback_reasons\": [";
    bool first_reason = true;
    for (auto fallback : plan.fallback_reasons()) {
        out << (first_reason ? "" : ", ") << json_string(fallback_id(fallback));
        first_reason = false;
    }
    out << "],\n";
    write_residency(out, report);
    write_shadow_receiver(out, report);
    out << std::format("         \"history\": {{\"previous_surface_available\": {}, \"taa_history_used\": {}, "
                       "\"lighting_invalidated\": {}, \"path_sample_begin\": {}}},\n",
                       plan.previous_surface_available, plan.temporal_history_used, plan.lighting_history_invalidated,
                       report.path_sample_begin ? std::to_string(*report.path_sample_begin) : "null");
    auto const& gi = plan.indirect;
    auto const  numeric = [](std::optional<unsigned> value) { return value ? std::to_string(*value) : "null"; };
    auto const  retention = gi.retained_cells ? "\"valid_cell\"" : "null";
    auto const  deferred = gi.probe_requests > gi.probe_updates ? "\"update_budget\"" : "null";
    auto const  selection = gi.reflection_pixels > gi.reflection_slots ? "\"rotating_budget\"" : "null";
    out << std::format(
        "         \"indirect_work\": {{\"view\": {}, \"ray_limit\": {}, \"probe_requests\": {}, "
        "\"probe_updates\": {}, \"probe_queries\": {}, \"retained_cells\": {}, \"oldest_retained_frames\": {}, "
        "\"retention_reason\": {}, \"probe_deferral\": {}, \"reflection_pixels\": {}, \"reflection_slots\": {}, "
        "\"reflection_first\": {}, \"accumulates_reflections\": {}, \"retained_slots\": {}, \"oldest_reflection_frames\": {}, \"reflection_requests\": {}, \"reflection_queries\": {}, \"reflection_deferral\": {}}},\n",
        json_string(indirect_view_names.at(static_cast<unsigned>(effective.indirect_debug))), effective.indirect_ray_budget,
        gi.probe_requests, gi.probe_updates, gi.probe_queries, gi.retained_cells, gi.oldest_retained_frames, retention, deferred,
        gi.reflection_pixels, gi.reflection_slots, gi.reflection_first, gi.accumulates_reflections, gi.reflection_retained,
        gi.oldest_reflection_frames, numeric(gi.reflection_requests), numeric(gi.reflection_queries), selection);
    auto const& pages = plan.directional_pages;
    out << std::format("         \"directional_pages\": {{\"requested\": {}, \"enabled\": {}, \"complete_depth\": {}, \"admitted\": {}, "
                       "\"receivers\": {}, \"rejected\": {}, \"requests\": {}, \"ready\": {}, \"invalid\": {}, \"redrawn\": {}, "
                       "\"pending\": {}, \"bytes\": {}, \"revision\": {}}},\n",
                       requested.directional_shadow_pages, effective.directional_shadow_pages, pages.complete_depth, pages.admitted,
                       pages.considered, pages.rejected, pages.requested, pages.ready, pages.invalid, pages.redrawn, pages.pending,
                       pages.bytes, pages.coverage_revision);
    out << "         \"ray_meshes\": [";
    bool first_mesh = true;
    for (auto const& mesh : report.ray_meshes) {
        out << std::format(
            "{}{{\"entity\": {}, \"primitive\": {}, \"placements\": {}, \"triangles\": {}, \"pose_atlas\": {}, "
            "\"cpu_root\": {}, \"gpu_root\": {}, \"gpu_built\": {}, \"gpu_refitted\": {}, \"traversal\": \"{}\", \"fallback\": \"{}\", \"owners\": [",
            first_mesh ? "" : ", ", mesh.entity, mesh.primitive, mesh.placements, mesh.triangles, mesh.pose_atlas, mesh.cpu_root,
            mesh.gpu_root, mesh.gpu_built, mesh.gpu_refitted, scene::ray_traversal_names.at(static_cast<unsigned>(mesh.traversal)),
            ray_mesh_fallback_name(mesh.fallback));
        bool first_owner = true;
        for (auto const& owner : mesh.owners) {
            out << std::format("{}{{\"entity\": {}, \"primitive\": {}, \"page\": {}}}", first_owner ? "" : ", ", owner.entity,
                               owner.primitive, owner.page);
            first_owner = false;
        }
        out << "]}";
        first_mesh = false;
    }
    out << "],\n";
    auto const& work = plan.shadow_work;
    out << std::format("         \"shadow_work\": {{\"directional_views\": {}, \"local_requested\": {}, \"local_selected\": {}, "
                       "\"local_deferred\": {}, \"ray_views\": {}, \"missing_views\": {}, \"over_budget_views\": {}, "
                       "\"max_deferred_frames\": {}, \"updated_pages\": {}, \"draw_regions\": {}, \"requests\": [",
                       work.directional_views, work.requested_views, work.selected_views, work.deferred_views, work.ray_views,
                       work.missing_views, work.over_budget_views, work.max_deferred_frames, work.updated_pages, work.draw_regions);
    bool first = true;
    for (auto const& request : report.shadow_requests) {
        auto const source = request.source == LocalShadowSource::Updated ? "map"
                            : request.source == LocalShadowSource::Ray   ? "ray"
                                                                         : "missing";
        out << std::format(
            "{}{{\"light\": {}, \"face\": {}, \"slice\": {}, \"page_mask\": \"{:016x}\", \"age_frames\": {}, \"source\": \"{}\"}}",
            first ? "" : ", ", request.light, request.face, request.slice, request.page_mask, request.deferred_frames, source);
        first = false;
    }
    out << "]},\n         ";
}

// Derive consumers from the completed plan. A cached producer keeps its
// identity, but its own inputs were not consumed this frame.
void write_products(std::ostream& out, FramePlan const& plan) {
    out << "         \"products\": {";
    bool first = true;
    for (auto const& [product, name, external] : frame_products()) {
        char const* producer = nullptr;
        bool        cached = false;
        if (includes(plan.published, product))
            producer = product == FrameProduct::PreviousDepthPyramid ? "depth_pyramid" : "scene_publication";
        for (unsigned index = 0; index < stages.size(); ++index) {
            auto const& pass = plan.passes[index];
            if (pass.required && includes(pass.writes, product)) {
                producer = stages[index].key;
                cached = !pass.execute;
                break;
            }
        }
        if (!producer)
            continue;
        out << (first ? "\n" : ",\n");
        first = false;
        out << std::format("           \"{}\": {{\"producer\": \"{}\", \"source\": \"{}\", \"consumers\": [", name, producer,
                           product == FrameProduct::PreviousDepthPyramid ? "previous_frame"
                           : cached                                      ? "cache"
                           : includes(plan.published, product)           ? "publication"
                                                                         : "frame");
        bool comma = false;
        for (unsigned index = 0; index < stages.size(); ++index) {
            auto const& pass = plan.passes[index];
            if (pass.execute && includes(pass.reads, product)) {
                out << (comma ? ", " : "") << json_string(stages[index].key);
                comma = true;
            }
        }
        out << "], \"export\": " << (external ? json_string(external) : "null")
            << ", \"selected\": " << (plan.available() && plan.output_product == product ? "true" : "false") << "}";
    }
    out << "\n         },\n";
}

// Report the contribution switches separately from provider names. Paths own
// their estimators even when no composable method is active.
std::string json_contributions(FrameOptions const& options) {
    return std::format("{{\"surface_emission\": {}, \"direct_diffuse\": {}, \"direct_specular\": {}, "
                       "\"indirect_diffuse\": {}, \"indirect_specular\": {}, \"environment_lighting\": {}, "
                       "\"visible_background\": {}, \"transmission\": {}, \"participating_media\": {}, \"shadows\": {}}}",
                       options.surface_emission, options.direct_diffuse, options.direct_specular,
                       options.diffuse_indirect != scene::DiffuseIndirect::Off, options.specular_indirect != scene::SpecularIndirect::Off,
                       options.environment_lighting, options.visible_background, options.transmission, options.participating_media,
                       options.technique != Technique::Off);
}

void write_frame(std::ostream& out, const FrameReport& report) {
    const auto& plan = report.plan;
    const auto  output = plan.requested.output;
    const auto  technique = plan.requested.technique;
    const auto  samples = report.samples_per_pixel;
    auto const& camera = report.camera;
    out << "        {";
    write_work_limits(out, report);
    out << std::format("\"contributions\": {{\"requested\": {},\n                           \"effective\": {}}},\n         ",
                       json_contributions(plan.requested), json_contributions(plan.effective));
    if (auto const& sample = report.route_sample) {
        out << std::format("\"route_sample\": {{\"frame_id\": {}, \"submission_id\": {}, \"settings_identity\": \"{}\", "
                           "\"adapter_luid\": [{}, {}], \"draw_wait_ms\": {}, \"cpu_record_ms\": {}, \"gpu_ms\": {}, "
                           "\"terrain_chunks\": {}, \"terrain_triangles\": {}, ",
                           sample->frame_id, sample->submission_id, sample->settings_identity, sample->adapter_luid_low,
                           sample->adapter_luid_high, sample->draw_wait_ms, sample->cpu_record_ms,
                           sample->gpu_ms ? std::format("{}", *sample->gpu_ms) : "null", sample->terrain_chunks, sample->terrain_triangles);
        auto const& lod = sample->mesh_lod;
        auto const& pages = lod.paging;
        auto const& displacement = sample->displacement;
        out << std::format("\"mesh_lod\": {{\"eligible_sections\": {}, \"coarsened_sections\": {}, \"source_triangles\": {}, "
                           "\"rendered_triangles\": {}, \"derived_bytes\": {}, \"cluster_instances\": {}, \"maximum_error_pixels\": {}}}, ",
                           lod.eligible_sections, lod.coarsened_sections, lod.source_triangles, lod.rendered_triangles, lod.derived_bytes,
                           lod.cluster_instances,
                           std::isfinite(lod.maximum_error_pixels) ? std::format("{}", lod.maximum_error_pixels) : "null");
        out << std::format("\"detail_pages\": {{\"pages\": {}, \"requested\": {}, \"resident\": {}, \"over_budget\": {}, "
                           "\"resident_bytes\": {}, \"fallback_index_bytes\": {}, \"loads\": {}}}, ",
                           pages.pages, pages.requested, pages.resident, pages.over_budget, pages.resident_bytes, pages.fallback_bytes,
                           pages.loads);
        out << std::format("\"displacement\": {{\"requested_sections\": {}, \"displaced_sections\": {}, \"source_triangles\": {}, "
                           "\"displaced_triangles\": {}, \"derived_bytes\": {}}}",
                           displacement.requested_sections, displacement.displaced_sections, displacement.source_triangles,
                           displacement.displaced_triangles, displacement.derived_bytes);
        out << "},\n         ";
    }
    out << std::format(
        "\"output\": {}, \"technique\": {},\n"
        "         \"diffuse_indirect\": {{\"requested\": \"{}\", \"effective\": {}}},\n"
        "         \"specular_indirect\": {{\"requested\": \"{}\", \"effective\": {}}},\n"
        "         \"hybrid_shadow_distance_m\": {},\n"
        "         \"ray_geometry_mode\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"ray_build_method\": {{\"requested\": \"{}\", \"effective\": \"{}\"}},\n"
        "         \"ray_instance_builder\": {{\"requested\": \"{}\", \"effective\": \"{}\"}},\n"
        "         \"ray_instance_rebuild_percent\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"gpu_binary_bvh\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"split_ray_triangles\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"ray_traversal\": {{\"requested\": \"{}\", \"effective\": \"{}\"}},\n"
        "         \"async_software_blas\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"gpu_occlusion_culling\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"gpu_shadow_culling\": {{\"requested\": {}, \"effective\": {}, \"dirty_views\": {}, \"indirect_views\": {}, \"direct_views\": {}}},\n"
        "         \"wave_culling\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"requested_samples_per_pixel\": {}, \"samples_per_pixel\": {}, \"reference_bounces\": {},\n"
        "         \"exposure_ev\": {}, \"eye_adaptation\": {}, \"requested_path_samples_per_frame\": {}, \"path_samples_per_frame\": {},\n"
        "         \"path_phase_target_ms\": {{\"requested\": {}, \"effective\": {}}},\n"
        "         \"path_denoising\": {}, \"mesh_light_sampling\": {}, \"spectral_absorption\": {}, \"direct_light_sampling\": \"{}\",\n"
        "         \"requested_direct_light_sampling\": \"{}\", \"direct_sampling_fallback\": {}, \"path_integrator\": {},\n"
        "         \"camera\": {{\"entity\": {}, \"position_m\": [{}, {}, {}], \"yaw_rad\": {}, \"pitch_rad\": {},\n"
        "                    \"vertical_fov_degrees\": {}, \"near_m\": {}, \"far_m\": {}, \"roll_rad\": {},\n"
        "                    \"projection\": {}, \"aspect_ratio\": {}, \"orthographic_size_m\": [{}, {}], \"reflected_y\": {}}},\n"
        "         \"linear_product\": {}, \"path_sequence\": {},\n"
        "         \"artifacts\": {{\"display\": {}, \"linear\": {}}},\n"
        "         \"frame_generation_inputs\": {{\"requested\": {}, \"effective\": {}, \"fallback\": {}}},\n"
        "         \"providers\": {{\"output\": {}, \"visibility\": {}, \"occlusion\": {},\n"
        "                       \"reflections\": {}, \"diffuse\": {}, \"primary\": {}, \"reconstruction\": {}}},\n",
        json_path(outputs[static_cast<unsigned>(output)].file_stem),
        output == Output::PathReference ? "null" : json_path(techniques[static_cast<unsigned>(technique)].file_stem),
        scene::diffuse_indirect_names.at(static_cast<unsigned>(plan.requested.diffuse_indirect)),
        plan.diffuse.effective == FrameProvider::Unavailable
            ? "null"
            : json_string(scene::diffuse_indirect_names.at(static_cast<unsigned>(plan.effective.diffuse_indirect))),
        scene::specular_indirect_names.at(static_cast<unsigned>(plan.requested.specular_indirect)),
        plan.reflections.effective == FrameProvider::Unavailable
            ? "null"
            : json_string(scene::specular_indirect_names.at(static_cast<unsigned>(plan.effective.specular_indirect))),
        plan.visibility.effective == FrameProvider::HybridShadows ? std::format("{}", plan.effective.hybrid_shadow_distance_m) : "null",
        json_string(ray_geometry_id(plan.requested.ray_geometry_mode)), json_string(ray_geometry_id(plan.effective.ray_geometry_mode)),
        scene::ray_build_names.at(static_cast<unsigned>(plan.requested.ray_build.build)),
        scene::ray_build_names.at(static_cast<unsigned>(plan.effective.ray_build.build)),
        scene::ray_build_names.at(static_cast<unsigned>(plan.requested.ray_build.instance_build)),
        scene::ray_build_names.at(static_cast<unsigned>(plan.effective.ray_build.instance_build)),
        plan.requested.ray_build.instance_rebuild_percent, plan.effective.ray_build.instance_rebuild_percent,
        plan.requested.ray_build.gpu_binary, plan.effective.ray_build.gpu_binary, plan.requested.ray_build.split_triangles,
        plan.effective.ray_build.split_triangles, scene::ray_traversal_names.at(static_cast<unsigned>(plan.requested.ray_build.traversal)),
        scene::ray_traversal_names.at(static_cast<unsigned>(plan.effective.ray_build.traversal)), plan.requested.ray_build.asynchronous,
        plan.effective.ray_build.asynchronous, plan.requested.gpu_occlusion_culling, plan.effective.gpu_occlusion_culling,
        plan.requested.gpu_shadow_culling, plan.effective.gpu_shadow_culling, plan.dirty_shadow_views, plan.gpu_shadow_views,
        plan.dirty_shadow_views - plan.gpu_shadow_views, plan.requested.wave_culling, plan.effective.wave_culling,
        samples ? std::to_string(plan.requested.reference_samples) : "null", samples ? std::to_string(*samples) : "null",
        samples ? std::to_string(plan.effective.reference_bounces) : "null", plan.effective.exposure_ev, plan.effective.eye_adaptation,
        samples ? std::format("{}", report.requested_path_samples_per_frame.value_or(plan.requested.reference_samples_per_frame)) : "null",
        plan.effective.reference_samples_per_frame, report.requested_phase_target_ms.value_or(plan.requested.path_phase_target_ms),
        plan.effective.path_phase_target_ms, plan.executes(Stage::Denoise), plan.effective.mesh_light_sampling,
        plan.effective.spectral_absorption,
        scene::direct_light_sampling_names.at(static_cast<unsigned>(plan.effective.direct_light_sampling)),
        scene::direct_light_sampling_names.at(static_cast<unsigned>(plan.requested.direct_light_sampling)),
        plan.direct_sampling_fallback == FrameFallback::None ? "null" : json_string(fallback_id(plan.direct_sampling_fallback)),
        plan.integrates_paths() ? json_string(plan.path_integrator()) : "null", report.camera_entity, camera.position.x, camera.position.y,
        camera.position.z, camera.yaw, camera.pitch, camera.vertical_fov_degrees, camera.near_distance_m, camera.far_distance_m,
        camera.roll, json_string(camera.projection_kind == scene::CameraProjection::Orthographic ? "orthographic" : "perspective"),
        camera.aspect_ratio, camera.orthographic_width_m, camera.orthographic_height_m, camera.reflected_y,
        report.linear.empty() ? "null"
        : plan.effective.indirect_debug != IndirectDebug::None
            ? json_string(indirect_view_names.at(static_cast<unsigned>(plan.effective.indirect_debug)))
            : json_string(samples ? "raw_path_radiance" : "composited_scene_radiance"),
        samples ? json_string("pixel_sample_hash_v1") : "null", json_path(report.display), json_path(report.linear),
        plan.requested.frame_generation, plan.effective.frame_generation,
        plan.generation_fallback == FrameFallback::None ? "null" : json_string(fallback_id(plan.generation_fallback)),
        json_provider(plan.output_producer), json_provider(plan.visibility), json_provider(plan.occlusion), json_provider(plan.reflections),
        json_provider(plan.diffuse), json_provider(plan.primary), json_provider(plan.reconstruction));
    auto const& ownership = plan.transport;
    bool const  active = plan.available() && (ownership.paths || ownership.surface);
    out << std::format("         \"transport\": {{\"requested\": \"{}\", \"effective\": {}, \"reference_override\": {}, \"owners\": {{",
                       plan.requested.path_transport ? "path" : "composable",
                       active ? json_string(plan.integrates_paths() ? "path" : "composable") : "null",
                       plan.requested.output == Output::PathReference);
    for (unsigned index = 0; index < renderer::transport_names.size(); ++index) {
        auto const term = static_cast<renderer::TransportTerm>(index);
        out << std::format("{}\"{}\": \"{}\"", index ? ", " : "", renderer::transport_names[index], active ? ownership.owner(term) : "off");
    }
    out << "}},\n         \"stages\": {\n";
    for (unsigned index = 0; index < stages.size(); ++index) {
        const auto  stage = static_cast<Stage>(index);
        const auto& pass = plan.pass(stage);
        const auto  ms = report.timings.stage(stage);
        const bool  measured = pass.execute && report.timings.measured(stage) && std::isfinite(ms) && ms >= 0.0;
        out << std::format("           \"{}\": {{\"required\": {}, \"executed\": {}, \"cached\": {}, \"milliseconds\": {}}}{}\n",
                           stages[index].key, pass.required, pass.execute, pass.required && !pass.execute,
                           measured ? std::format("{}", ms) : "null", index + 1 == stages.size() ? "" : ",");
    }
    out << "         },\n";
    write_products(out, plan);
    auto const& scaling = report.upscaling;
    out << std::format("         \"upscaling\": {{\"requested_quality\": {}, \"effective_quality\": {}, "
                       "\"render_size\": [{}, {}], \"display_size\": [{}, {}], \"provider\": {}, \"unavailable_reason\": {}, "
                       "\"jitter_phases\": {}, \"frames\": {}, \"resets\": {}}}}}",
                       scaling.requested_quality, scaling.effective_quality, scaling.render_width, scaling.render_height,
                       scaling.display_width, scaling.display_height, json_string(scaling.provider),
                       json_string(scaling.unavailable_reason), scaling.jitter_phases, scaling.frames, scaling.resets);
}

void write_memory_segment(std::ostream& out, std::optional<graphics::VideoMemorySample> const& sample) {
    if (sample) {
        out << std::format("{{\"usage_bytes\": {}, \"budget_bytes\": {}, \"sampled_peak_usage_bytes\": {}, \"headroom_bytes\": {}}}",
                           sample->current.usage_bytes, sample->current.budget_bytes, sample->peak_usage_bytes, sample->headroom_bytes());
    } else {
        out << "null";
    }
}

void write_allocations(std::ostream& out, graphics::ResourceMemoryStats const& stats) {
    out << std::format("{{\"live_allocations\": {}, \"allocation_count\": {}, \"allocated_bytes\": {}, \"peak_allocated_bytes\": {}, "
                       "\"pending_retirement_bytes\": {}, \"unmeasured_allocations\": {}}}",
                       stats.live_allocations, stats.allocation_count, stats.allocated_bytes, stats.peak_allocated_bytes,
                       stats.pending_retirement_bytes, stats.unmeasured_allocations);
}

void write_scene(std::ostream& out, const SceneReport& report) {
    const auto& uploads = report.uploads;
    out << std::format("    {{\"path\": {}, \"resident_meshes\": {}, \"entities\": {},\n", json_path(report.path), uploads.meshes_in_use,
                       report.entities);
    out << "     \"local_memory\": ";
    write_memory_segment(out, report.gpu_memory.local);
    out << ",\n     \"nonlocal_memory\": ";
    write_memory_segment(out, report.gpu_memory.nonlocal);
    out << ",\n     \"gpu_committed_resources\": {\"total\": ";
    write_allocations(out, report.gpu_memory.total);
    auto const& admission = report.gpu_memory.admission;
    out << std::format(
        ",\n      \"optional_growth\": {{\"last_result\": {}, \"requested_bytes\": {}, \"charged_bytes\": {}, "
        "\"reserved_growth_bytes\": {}, \"peak_requested_bytes\": {}, \"peak_growth_bytes\": {}, \"reductions\": {}, \"denials\": {}}}",
        json_string(graphics::admission_name(admission.last)), admission.requested_bytes, admission.charged_bytes,
        admission.reserved_growth_bytes, admission.peak_requested_bytes, admission.peak_growth_bytes, admission.reductions,
        admission.denials);
    out << ",\n      \"subsystems\": {\n";
    for (std::size_t index = 0; index < report.gpu_memory.subsystems.size(); ++index) {
        out << std::format("       {}: ", json_string(graphics::memory_subsystem_names[index]));
        write_allocations(out, report.gpu_memory.subsystems[index]);
        out << (index + 1 == report.gpu_memory.subsystems.size() ? "\n" : ",\n");
    }
    out << "      }}";
    out << std::format(
        ",\n     \"uploads\": {{\"mesh_uploads\": {}, \"texture_uploads\": {}, \"instance_bytes\": {},\n"
        "                 \"ray_tlas_rebuilt\": {}, \"ray_blas_uploaded\": {}, \"ray_tlas_refitted\": {},\n"
        "                 \"ray_tlas_quality_rebuilt\": {},\n"
        "                 \"ray_blas_builds\": {}, \"ray_blas_refits\": {}, \"ray_deformed_triangles\": {},\n"
        "                 \"ray_blas_background\": {}, \"ray_blas_pending\": {}, \"ray_atlas_meshes\": {},\n"
        "                 \"ray_atlas_pending\": {}, \"ray_atlas_background\": {},\n"
        "                 \"ray_gpu_dispatches\": {}, \"ray_gpu_topology_bytes\": {}, \"ray_gpu_scratch_bytes\": {}, \"ray_node_upload_bytes\": {},\n"
        "                 \"ray_gpu_meshes\": {}, \"ray_gpu_refit_meshes\": {}, \"ray_gpu_fallback_meshes\": {},\n"
        "                 \"ray_atlas_single_leaves\": {}, \"ray_atlas_binary_fallbacks\": {},\n"
        "                 \"ray_atlas_node_bytes\": {}, \"ray_atlas_triangle_bytes\": {},\n"
        "                 \"ray_static_atlas_uploaded\": {}, \"ray_deformed_atlas_uploaded\": {}}},\n",
        uploads.mesh_uploads, uploads.texture_uploads, uploads.instance_bytes, uploads.ray_tlas_rebuilt, uploads.ray_blas_uploaded,
        uploads.ray_tlas_refitted, uploads.ray_tlas_quality_rebuilt, uploads.ray_blas_builds, uploads.ray_blas_refits,
        uploads.ray_deformed_triangles, uploads.ray_blas_background, uploads.ray_blas_pending, uploads.ray_atlas_meshes,
        uploads.ray_atlas_pending, uploads.ray_atlas_background, uploads.ray_gpu_dispatches, uploads.ray_gpu_topology_bytes,
        uploads.ray_gpu_scratch_bytes, uploads.ray_node_upload_bytes, uploads.ray_gpu_meshes, uploads.ray_gpu_refit_meshes,
        uploads.ray_gpu_fallback_meshes, uploads.ray_atlas_single_leaves, uploads.ray_atlas_binary_fallbacks, uploads.ray_atlas_node_bytes,
        uploads.ray_atlas_triangle_bytes, uploads.ray_static_atlas_uploaded, uploads.ray_deformed_atlas_uploaded);
    const auto& staging = report.staging;
    out << std::format("     \"upload_staging\": {{\"staged_bytes\": {}, \"reusable_capacity_bytes\": {},\n"
                       "                         \"reusable_allocations\": {}, \"reuses\": {},\n"
                       "                         \"transient_allocations\": {}, \"deferred_resources\": {}}},\n"
                       "     \"captures\": [\n",
                       staging.staged_bytes, staging.reusable_capacity_bytes, staging.reusable_allocations, staging.reuses,
                       staging.transient_allocations, staging.deferred_resources);
    for (std::size_t index = 0; index < report.captures.size(); ++index) {
        write_frame(out, report.captures[index]);
        out << (index + 1 == report.captures.size() ? "\n" : ",\n");
    }
    out << "     ]}";
}
} // namespace

void write_capture_report(std::ostream& out, const CaptureReport& report) {
    out << std::format("{{\n  \"schema_version\": 1,\n  \"status\": \"success\",\n  \"resolution\": [{}, {}],\n"
                       "  \"timing_scope\": \"{}\",\n  \"scenes\": [\n",
                       report.width, report.height, report.camera_route ? "camera_route" : "final_frame");
    for (std::size_t index = 0; index < report.scenes.size(); ++index) {
        write_scene(out, report.scenes[index]);
        out << (index + 1 == report.scenes.size() ? "\n" : ",\n");
    }
    out << "  ]\n}\n";
}

} // namespace tajs::capture
