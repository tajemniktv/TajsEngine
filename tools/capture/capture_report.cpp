#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/geometry_inventory.h"
#include "engine/renderer/frame/settings_report.h"
#include "tools/capture/capture.h"

#include "tajs_build_identity.h"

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

std::string shadow_reason(ShadowReceiverResult const& result, FramePlan const& plan) {
    auto const& sample = result.sample;
    if (result.source == ReceiverSource::Background) {
        return "\"no_receiver\"";
    }
    if (result.source == ReceiverSource::Ambiguous) {
        return result.sample.receiver_count > 1 || result.sample.path_count > 1 ? "\"multiple_fragments\"" : "\"conflicting_sources\"";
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
            return "\"deferred_map\"";
        case ReceiverSelection::Evaluated:
            break;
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
    constexpr std::array sources{"background", "ambiguous", "inactive", "suppressed", "uncovered", "map", "ray"};
    constexpr std::array occlusion{"unknown", "blocked", "clear", "incomplete"};
    auto const           participant = [](std::optional<ShadowParticipant> const& row) -> std::string {
        if (!row) {
            return "null";
        }
        return std::format("{{\"entity\": {}, \"primitive\": {}, \"page\": {}, \"lod\": {}}}", row->entity, row->primitive, row->page,
                           row->lod);
    };
    auto const vector = [](DirectX::XMFLOAT3 v) { return std::format("[{}, {}, {}]", v.x, v.y, v.z); };
    bool const map = result.source == ReceiverSource::Map;
    bool const ray = result.source == ReceiverSource::Ray;
    bool const tested = sample.selection == ReceiverSelection::Evaluated || sample.selection == ReceiverSelection::Suppressed;
    out << std::format(
        "         \"shadow_receiver\": {{\"scope\": \"opaque_or_masked\", \"pixel\": [{}, {}], \"light_slot\": {}, \"light_entity\": {}, "
        "\"frame\": {}, \"scene_revision\": {}, \"receiver\": {}, \"position_m\": {}, \"source\": \"{}\", "
        "\"visibility\": {}, \"map_weight\": {}, \"ray_weight\": {}, \"fallback\": {}, "
        "\"complete_geometry\": {}, \"caster\": {}, \"ray_result\": \"{}\", ",
        sample.request.x, sample.request.y, sample.request.light, result.light_entity, result.frame_id, result.publication.scene_revision,
        participant(result.receiver), result.receiver ? vector(sample.position_m) : "null",
        sources.at(static_cast<unsigned>(result.source)), result.receiver ? std::format("{}", sample.visibility) : "null", map ? 1.F : 0.F,
        ray ? 1.F : 0.F, shadow_reason(result, report.plan), result.complete_geometry, participant(result.caster),
        occlusion.at(static_cast<unsigned>(result.ray_result)));
    if (report.composited_entity) {
        out << std::format("\"composited_entity\": {}, ", *report.composited_entity);
    }
    if (tested && result.receiver && (sample.flags & (MapAttempted | RayIssued))) {
        if (sample.request.light == 0)
            out << std::format(R"("geometric_normal": {}, "smooth_normal": {}, )", vector(sample.geometric), vector(sample.smooth_normal));
        if (sample.flags & ProjectionAttempted) {
            bool const applied = sample.flags & ReceiverProjected;
            auto const status = applied ? "applied" : (sample.flags & ProjectionAmbiguous) ? "ambiguous" : "declined";
            // Maps store the tested receiver before bias. Ray evidence
            // records the exact origin passed to the tracer, including bias.
            auto anchor = sample.origin_m;
            if (ray) {
                anchor.x -= sample.bias_m.x;
                anchor.y -= sample.bias_m.y;
                anchor.z -= sample.bias_m.z;
            }
            out << std::format(R"("source_projection": {{"status": "{}", "anchor_m": {}}}, )", status, applied ? vector(anchor) : "null");
        }
        if (sample.request.light == 0 && map && sample.comparison.w > 0) {
            out << std::format(
                R"("primary_hard_tap": {{"bias_m": {}, "projected_depth": {}, "comparison_depth": {}, "stored_depth": {}}}, )",
                vector(sample.bias_m), sample.comparison.x, sample.comparison.y, sample.comparison.z);
        }
    }
    out << "\"map\": ";
    if (tested && result.receiver && (sample.flags & MapAttempted)) {
        bool const local = sample.request.light != 0;
        out << std::format("{{\"kind\": \"{}\", \"region\": {}, \"next_weight\": {}, \"covered\": {}, \"visibility\": {}, "
                           "\"deferred\": {}}}",
                           local                ? "local_slice"
                           : sample.region >= 4 ? "detail_page"
                                                : "cascade",
                           (map || (sample.flags & DeferredMap)) ? std::to_string(sample.region) : "null", sample.next_cascade_weight, map,
                           map ? std::format("{}", sample.map_visibility) : "null", (sample.flags & DeferredMap) != 0);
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
    out << std::format(
        "         \"mesh_residency\": {{\"error_px\": {}, \"levels\": [{}, {}, {}], "
        "\"requested\": {}, \"resident\": {}, \"retained\": {}, \"degraded\": {}, \"partial_pages\": {}, \"over_budget\": {}, \"unmet_pages\": {}, \"recovery_growth_bytes\": {}, \"recovered_sections\": {}, "
        "\"requested_bytes\": {}, \"resident_bytes\": {}, \"fallback_bytes\": {}, \"committed_bytes\": {}, \"reserved_tiles\": {}, "
        "\"pinned_bytes\": {}, \"ancestor_bytes\": {}, \"allocation_slack_bytes\": {}, \"spare_bytes\": {}, "
        "\"staging_bytes\": {}, \"device_peak_bytes\": {}, \"page_rows\": {}, \"uploads\": {}, "
        "\"device_denied\": {}, \"row_denied\": {}, \"backing_denied\": {}, \"fallback\": {}, \"ranges\": [",
        pages.target_error_pixels, pages.level_counts[0], pages.level_counts[1], pages.level_counts[2], pages.requested, pages.resident,
        pages.retained, pages.degraded, pages.partial_pages, pages.over_budget, pages.unmet_pages, pages.recovery_growth_bytes,
        pages.routing.recovered, pages.requested_bytes, pages.resident_bytes, pages.fallback_bytes, pages.committed_bytes,
        pages.reserved_tiles, pages.pinned_bytes, pages.ancestor_bytes, pages.allocation_slack_bytes, pages.spare_bytes,
        pages.staging_bytes, pages.peak_bytes, pages.page_rows, pages.uploads, pages.device_denied, pages.row_denied, pages.backing_denied,
        json_string(mesh_page_fallback_name(pages.fallback)));
    bool first = true;
    for (auto const& range : report.page_uploads) {
        out << std::format("{}{{\"source\": {}, \"group\": {}, \"level\": {}, \"staging_offset\": {}, \"bytes\": {}}}", first ? "" : ", ",
                           range.source, range.group, range.level, range.staging_offset, range.bytes);
        first = false;
    }
    out << "]},\n";
    auto const& mips = report.material_mips;
    auto const  policy = material_mip_policy(report.plan);
    auto const  reader = policy.full_chain_reader ? json_string(stages.at(static_cast<unsigned>(*policy.full_chain_reader)).key) : "null";
    std::string pins;
    for (unsigned i = 1; i < mips.pin_counts.size(); ++i) {
        if (!mips.pin_counts[i]) {
            continue;
        }
        if (!pins.empty()) {
            pins += ',';
        }
        pins += std::format("{}:{}", json_string(material_mip_pin_label(static_cast<MaterialMipPin>(i)).id), mips.pin_counts[i]);
    }
    out << std::format(
        "         \"material_mips\": {{\"mip_policy\": {}, \"full_chain_reader\": {}, \"pin_counts\": {{{}}}, \"requested_kib\": {}, \"effective_kib\": {}, \"streamed\": {}, "
        "\"pinned\": {}, \"pinned_bytes\": {}, \"cpu_chain_bytes\": {}, \"requested_bytes\": {}, \"gpu_budget_bytes\": {}, \"cpu_budget_bytes\": {}, \"gpu_over_budget_bytes\": {}, \"cpu_over_budget_bytes\": {}, \"gpu_evictions\": {}, \"cpu_evictions\": {}, \"cpu_reloads\": {}, \"gpu_budget_blocked\": {}, \"requests\": {}, \"shared\": {}, \"pending\": {}, \"deferred\": {}, \"stale\": {}, "
        "\"gpu_admission_blocked\": {}, \"chart_builds\": {}, \"chart_vertices\": {}, \"chart_build_ms\": {}, \"chart_cache_hits\": {}, "
        "\"requested_mip\": {}, \"merged_mip\": {}, \"admitted_mip\": {}, \"resident_mip\": {}, \"coarser_than_requested\": {}, \"source_bytes\": {}, \"product_bytes\": {}, "
        "\"uploaded_bytes\": {}, \"copied_bytes\": {}, \"mapped_tiles\": {}, \"memory_pressure\": {}, \"pressure_reduced\": {}, \"reused_bytes\": {}, \"resident_bytes\": {}, \"pending_bytes\": {}}},\n",
        json_string(policy.id), reader, pins, report.plan.requested.material_mip_upload_kib, report.plan.effective.material_mip_upload_kib,
        mips.streamed, mips.pinned, mips.pinned_bytes, mips.cpu_chain_bytes, mips.requested_bytes, mips.gpu_budget_bytes,
        mips.cpu_budget_bytes, mips.gpu_over_budget_bytes, mips.cpu_over_budget_bytes, mips.gpu_evictions, mips.cpu_evictions,
        mips.cpu_reloads, mips.gpu_budget_blocked, mips.requests, mips.shared, mips.pending, mips.deferred, mips.stale,
        mips.gpu_admission_blocked, mips.chart_builds, mips.chart_vertices, mips.chart_build_ms, mips.chart_cache_hits, mips.requested_mip,
        mips.merged_mip, mips.admitted_mip, mips.resident_mip, mips.coarser_than_requested, mips.source_bytes, mips.product_bytes,
        mips.uploaded_bytes, mips.copied_bytes, mips.mapped_tiles, mips.memory_pressure, mips.pressure_reduced, mips.reused_bytes,
        mips.resident_bytes, mips.pending_bytes);
    auto write_atlas = [&](std::string_view key, RayAtlasUpdateStats const& atlas) {
        out << std::format("         \"{}\": {{\"action\": {}, \"reason\": {}, \"upload_bytes\": {}, \"gpu_copy_bytes\": {}, "
                           "\"capacity_bytes\": {}, \"overlap_bytes\": {}, \"retained_bytes\": {}, \"cpu_triangle_upload_bytes\": {}, "
                           "\"indexed_triangles\": {}, \"jobs\": {}}},\n",
                           key, json_string(ray_atlas_action_name(atlas.action)), json_string(ray_atlas_reason_name(atlas.reason)),
                           atlas.upload_bytes, atlas.gpu_copy_bytes, atlas.capacity_bytes, atlas.overlap_bytes, atlas.retained_bytes,
                           atlas.cpu_triangle_upload_bytes, atlas.indexed_triangles, atlas.jobs);
    };
    write_atlas("ray_atlas_update", report.ray_atlas_update);
    write_atlas("ray_pose_atlas_update", report.ray_pose_atlas_update);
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
    out << std::format(
        "         \"shadow_work\": {{\"directional_views\": {}, \"local_requested\": {}, \"local_selected\": {}, "
        "\"local_deferred\": {}, \"missing_views\": {}, \"over_budget_views\": {}, "
        "\"unmapped_rows\": {}, \"shared_rows\": {}, \"max_deferred_frames\": {}, \"updated_pages\": {}, \"draw_regions\": {}, \"requests\": [",
        work.directional_views, work.requested_views, work.selected_views, work.deferred_views, work.missing_views, work.over_budget_views,
        work.unmapped_rows, work.shared_rows, work.max_deferred_frames, work.updated_pages, work.draw_regions);
    bool first = true;
    for (auto const& request : report.shadow_requests) {
        auto const source = request.source == LocalShadowSource::Updated ? "map" : "missing";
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
        // A cached result still depends on the publication that built it,
        // even though it issued no geometry reads in this frame.
        if (product == FrameProduct::RasterScene || product == FrameProduct::RayScene) {
            out << R"(], "cached_dependents": [)";
            comma = false;
            for (unsigned index = 0; index < stages.size(); ++index) {
                auto const& pass = plan.passes[index];
                if (pass.required && !pass.execute && includes(plan.published, pass.writes) && includes(pass.reads, product)) {
                    out << (comma ? ", " : "") << json_string(stages[index].key);
                    comma = true;
                }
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

void write_geometry_trace(std::ostream& out, GeometryTrace const& trace) {
    out << std::format(R"("geometry_trace":{{"world":"{}","generation":{},"revision":{},"publication":{},"camera":"{:016x}",)"
                       R"("surface_revision":{},"previous_surface_revision":{},"rows":[)",
                       trace.world.world, trace.world.generation, trace.world.revision, trace.publication, trace.camera,
                       trace.surface_revision, trace.previous_surface_revision);
    bool first = true;
    for (auto const& row : trace.rows) {
        if (!first)
            out << ',';
        first = false;
        out << std::format(R"({{"entity":"{}","foliage_owner":"{}","primitive":{},"page":{},"residency":{},"lod":{},)"
                           R"("placement_handle":{},"section_handle":{},"camera_member":{},"caster_member":{},"ray_member":{},)"
                           R"("casts_shadows":{},"mesh_stream_hash":"{:016x}",)"
                           R"("source_hash":"{:016x}","pose_hash":"{:016x}","previous_positions_hash":"{:016x}",)"
                           R"("gpu_material_hash":"{:016x}","transform_hash":"{:016x}","vertex_allocation":{},"index_allocation":{},)"
                           R"("vertex_offset":{},"index_offset":{},"final_indirect_indices":{},"winning_pixels":{}}})",
                           row.key.entity, row.key.foliage_owner, row.key.primitive, row.key.page, static_cast<unsigned>(row.residency),
                           row.lod, row.logical.placement, row.logical.section, row.logical.readers.camera, row.logical.readers.caster,
                           row.logical.readers.rays, row.casts_shadows, row.geometry_hash, row.source_hash, row.pose_hash,
                           row.previous_positions_hash, row.material_hash, row.transform_hash, row.vertex_allocation, row.index_allocation,
                           row.vertex_offset, row.index_offset, trace.culling ? std::to_string(row.submitted_indices) : "null",
                           row.winning_pixels);
    }
    out << R"(],"indirect_commands":)";
    if (trace.culling) {
        out << '[';
        first = true;
        std::size_t index = 0;
        for (auto const& command : trace.culling->rows) {
            if (!first)
                out << ',';
            first = false;
            out << std::format(R"({{"row":{},"first_index":{},"index_count":{},"predicted":{},"submitted":{},"winning_pixels":{}}})",
                               command.source_row, command.first_index, command.index_count, command.predicted, command.submitted,
                               trace.command_pixels.at(index++));
        }
        out << ']';
    } else {
        out << "null";
    }
    out << "},\n         ";
}

void write_frame(std::ostream& out, const FrameReport& report) {
    const auto& plan = report.plan;
    const auto  output = plan.requested.output;
    const auto  technique = plan.requested.technique;
    const auto  samples = report.samples_per_pixel;
    auto const& camera = report.camera;
    out << "        {";
    if (report.geometry_trace)
        write_geometry_trace(out, *report.geometry_trace);
    out << "\"geometry_sources\": [";
    if (plan.geometry_sources) {
        bool first = true;
        for (auto const& [source, count] : plan.geometry_sources->sources) {
            if (!first)
                out << ", ";
            first = false;
            out << std::format(
                R"({{"producer": {}, "count": {}, "topology": {}, "surface": {}, "bounds": {}, "lifetime": {}, "raster": {}, "camera_detail": {}, "ray_query": {}, "exact_rays": {}, "limitation": {}}})",
                json_string(source.producer), count, json_string(source.topology), json_string(source.surface), json_string(source.bounds),
                json_string(source.lifetime), source.raster, source.camera_detail, json_string(source.ray_query), source.exact_rays,
                json_string(source.limitation));
        }
    }
    out << "], ";
    write_work_limits(out, report);
    auto const settings = settings_report(plan);
    out << std::format("\"authored_settings\": {},\n         \"inactive_settings\": {},\n         "
                       "\"view_overrides\": {},\n         \"requested_settings\": {},\n         "
                       "\"capabilities\": {},\n         \"denied_resources\": {},\n         \"effective_settings\": {},\n         "
                       "\"providers\": {},\n         \"fallback_reasons\": {},\n         ",
                       settings.authored, settings.inactive, settings.view_overrides, settings.requested, settings.capabilities,
                       settings.denied_resources, settings.effective, settings.providers, settings.fallback_reasons);
    out << std::format("\"contributions\": {{\"requested\": {},\n                           \"effective\": {}}},\n         ",
                       json_contributions(plan.requested), plan.available() ? json_contributions(plan.effective) : "null");
    if (auto const& sample = report.route_sample) {
        out << std::format("\"route_sample\": {{\"frame_id\": {}, \"submission_id\": {}, \"settings_identity\": \"{}\", "
                           "\"adapter_luid\": [{}, {}], \"draw_wait_ms\": {}, \"cpu_record_ms\": {}, \"gpu_ms\": {}, "
                           "\"terrain_chunks\": {}, \"terrain_triangles\": {}, ",
                           sample->frame_id, sample->submission_id, sample->settings_identity, sample->adapter_luid_low,
                           sample->adapter_luid_high, sample->draw_wait_ms, sample->cpu_record_ms,
                           sample->gpu_ms ? std::format("{}", *sample->gpu_ms) : "null", sample->terrain_chunks, sample->terrain_triangles);
        auto const& counters = sample->ray_counters;
        auto const  stage = sample->ray_counter_stage;
        auto const  owner = counters.instrumented && stage != renderer::Stage::Count;
        auto const  valid = owner && counters.status == diagnostics::Status::Valid && !counters.overflow;
        // A projected receiver can issue both a nearest query and more than
        // one blocker test. These are attempts in one pass, not pixel counts.
        auto const& counts = counters.values;
        out << std::format(R"("pixel_samples": {}, "ray_instrumented": {}, "ray_counter_stage": {}, )", sample->pixel_samples,
                           counters.instrumented, owner ? json_string(renderer::stages[static_cast<unsigned>(stage)].key) : "null");
        out << std::format(R"("ray_queries": {}, "ray_any_hit_queries": {}, "ray_blockers": {}, )",
                           valid ? std::to_string(std::uint64_t{counts[0]} + counts[1]) : "null",
                           valid ? std::to_string(counts[1]) : "null", valid ? std::to_string(counts[22]) : "null");
        auto const& updates = sample->geometry_updates;
        out << std::format(
            R"("geometry_updates": {{"publications": {}, "repacks": {}, "upload_bytes": {}, "gpu_copy_bytes": {}, "peak_overlap_bytes": {}, "peak_cpu_triangle_upload_bytes": {}}}, )",
            updates.publications, updates.repacks, updates.upload_bytes, updates.gpu_copy_bytes, updates.peak_overlap_bytes,
            updates.peak_cpu_triangle_upload_bytes);
        out << std::format("\"detailed_gpu\": {}, \"details_truncated\": {}, \"gpu_details\": [", sample->detailed_gpu,
                           sample->details_truncated);
        for (unsigned i = 0; i < sample->gpu_details.size(); ++i) {
            auto const& d = sample->gpu_details[i];
            out << std::format("{}{{\"stage\":\"{}\",\"label\":{},\"parent\":{},\"ms\":{}}}", i ? "," : "",
                               renderer::stages[static_cast<unsigned>(d.stage)].key, json_string(d.label),
                               d.parent == ~0U ? "null" : std::to_string(d.parent), d.valid ? std::format("{}", d.milliseconds) : "null");
        }
        out << "], \"geometry_intervals\": [";
        for (auto const& interval : sample->geometry_intervals) {
            out << std::format(
                "{}{{\"stage\":\"{}\",\"label\":{},\"primitives\":{},\"vertex_invocations\":{},\"clip_input\":{},\"clip_output\":{},\"pixel_invocations\":{},\"passing_samples\":{}}}",
                &interval == &sample->geometry_intervals.front() ? "" : ",", renderer::stages[static_cast<unsigned>(interval.stage)].key,
                json_string(interval.label), interval.primitives, interval.vertex_invocations, interval.clip_input, interval.clip_output,
                interval.pixel_invocations, interval.passing_samples);
        }
        out << "], \"geometry_submissions\": {";
        bool comma = false;
        for (unsigned i = 0; i < sample->submissions.size(); ++i) {
            auto const& draws = sample->submissions[i];
            if (!draws.batches && !draws.gpu_counts_valid)
                continue;
            out << std::format(
                "{}\"{}\": {{\"batches\": {}, \"bindings\": {}, \"direct\": {}, \"indirect\": {}, "
                "\"primitive_base_calls\": {}, \"candidates\": {}, \"direct_fallbacks\": {}, \"gpu_commands\": {}, \"rejected\": {}}}",
                comma ? ", " : "", renderer::stages[i].key, draws.batches, draws.bindings, draws.direct, draws.indirect,
                draws.primitive_base_calls, draws.candidates, draws.direct_fallbacks,
                draws.gpu_counts_valid ? std::to_string(draws.gpu_commands) : "null",
                draws.gpu_counts_valid ? std::to_string(draws.rejected) : "null");
            comma = true;
        }
        out << "}, ";
        auto const& lod = sample->mesh_lod;
        auto const& pages = lod.paging;
        auto const& displacement = sample->displacement;
        if (lod.demand) {
            auto const&          demand = *lod.demand;
            constexpr std::array providers{"exact_indexed", "indexed_clusters", "whole_mesh", "fixed_pages", "virtualized", "fixed_world"};
            constexpr std::array quality{"inactive", "exact_source", "projected_error", "world_error", "matched_camera"};
            auto const           describe = [&](GeometryRequest request) { return quality.at(static_cast<std::size_t>(request.quality)); };
            out << std::format(R"("geometry_demand": {{"provider": "{}", "camera": "{}", "shadows": "{}", "rays": "{}"}}, )",
                               providers.at(static_cast<std::size_t>(demand.provider)), describe(demand.camera), describe(demand.shadows),
                               describe(demand.rays));
        }
        out << std::format(R"("resident_instances": {}, "replacement_index_bytes": {}, "coverage_index_bytes": {}, )",
                           lod.resident_instances, lod.replacement_bytes, lod.coverage_index_bytes);
        auto const& r = pages.routing;
        out << std::format(
            R"("geometry_sections": {{"paged": {}, "dense": {}, "small": {}, "fragmented": {}, "pending": {}, "admission": {}, "recovered": {}, "no_reduction": {}, "terrain": {}, "material": {}, "topology": {}, "dynamic": {}, "preselected": {}}}, )",
            r.paged, r.dense, r.small_meshes, r.fragmented, r.pending, r.admission, r.recovered, r.no_reduction, r.terrain, r.material,
            r.topology, r.dynamic, r.preselected);
        auto const& prep = pages.preparation;
        out << std::format(R"("page_patch": {}, )", prep.page_patch);
        out << std::format(R"("geometry_cpu_ms": {{"select": {}, "assemble": {}, "publish": {}}}, )", prep.select_ms, prep.assemble_ms,
                           prep.publish_ms);
        auto const& upload = pages.visibility;
        out << std::format(
            R"("visibility_upload": {{"meshes": {}, "payload_bytes": {}, "header_bytes": {}, "patched": {}, "resident_views": {}}}, )",
            upload.meshes, upload.payload_bytes, upload.header_bytes, upload.patched, upload.resident_views);
        out << std::format(
            "\"mesh_lod\": {{\"eligible_sections\": {}, \"coarsened_sections\": {}, \"source_triangles\": {}, "
            "\"rendered_triangles\": {}, \"derived_bytes\": {}, \"cluster_instances\": {}, \"maximum_error_pixels\": {}, \"maximum_error_m\": {}}}, ",
            lod.eligible_sections, lod.coarsened_sections, lod.source_triangles, lod.rendered_triangles, lod.derived_bytes,
            lod.cluster_instances, std::isfinite(lod.maximum_error_pixels) ? std::format("{}", lod.maximum_error_pixels) : "null",
            lod.maximum_error_m);
        out << std::format(
            "\"detail_pages\": {{\"watched_pages\": {}, \"feedback_refresh\": {}, \"feedback_age_frames\": {}, \"cpu_requests\": {}, \"gpu_requests\": {}, \"feedback_overflow\": {}, \"fully_resident\": {}, \"pending_sources\": {}, \"pages\": {}, \"requested\": {}, \"admitted\": {}, \"resident\": {}, \"degraded\": {}, \"partial_pages\": {}, \"over_budget\": {}, \"unmet_pages\": {}, \"recovery_growth_bytes\": {}, \"recovered_sections\": {}, "
            "\"resident_bytes\": {}, \"fallback_index_bytes\": {}, \"loads\": {}, \"uploads\": {}, \"retained\": {}, \"requested_bytes\": {}, \"pinned_bytes\": {}, \"committed_bytes\": {}, \"backing_limit_bytes\": {}, \"backing_denied\": {}, \"row_denied\": {}, \"device_denied\": {}}}, ",
            pages.watched_pages, pages.feedback_refresh, pages.feedback_age_frames, pages.cpu_requests, pages.gpu_requests,
            pages.feedback_overflow, pages.fully_resident, pages.pending_sources, pages.pages, pages.requested, pages.admitted,
            pages.resident, pages.degraded, pages.partial_pages, pages.over_budget, pages.unmet_pages, pages.recovery_growth_bytes,
            pages.routing.recovered, pages.resident_bytes, pages.fallback_bytes, pages.loads, pages.uploads, pages.retained,
            pages.requested_bytes, pages.pinned_bytes, pages.committed_bytes, mesh_page_backing_limit, pages.backing_denied,
            pages.row_denied, pages.device_denied);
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
        "         \"path_denoising\": {}, \"mesh_light_sampling\": {}, \"spectral_absorption\": {}, \"direct_light_sampling\": \"{}\",\n"
        "         \"requested_direct_light_sampling\": \"{}\", \"direct_sampling_fallback\": {}, \"path_integrator\": {},\n"
        "         \"camera\": {{\"entity\": {}, \"position_m\": [{}, {}, {}], \"yaw_rad\": {}, \"pitch_rad\": {},\n"
        "                    \"vertical_fov_degrees\": {}, \"near_m\": {}, \"far_m\": {}, \"roll_rad\": {},\n"
        "                    \"projection\": {}, \"aspect_ratio\": {}, \"orthographic_size_m\": [{}, {}], \"reflected_y\": {}}},\n"
        "         \"linear_product\": {}, \"path_sequence\": {},\n"
        "         \"artifacts\": {{\"display\": {}, \"linear\": {}, \"entity_ids\": {}}},\n"
        "         \"frame_generation_inputs\": {{\"requested\": {}, \"effective\": {}, \"fallback\": {}}},\n",
        json_path(outputs[static_cast<unsigned>(output)].file_stem),
        output == Output::PathReference ? "null" : json_path(techniques[static_cast<unsigned>(technique)].file_stem),
        scene::diffuse_indirect_names.at(static_cast<unsigned>(plan.requested.diffuse_indirect)),
        plan.diffuse.effective == FrameProvider::Unavailable
            ? "null"
            : json_string(scene::diffuse_indirect_names.at(static_cast<unsigned>(plan.effective.diffuse_indirect))),
        scene::specular_indirect_names.at(static_cast<unsigned>(plan.requested.specular_indirect)),
        plan.specular.effective == FrameProvider::Unavailable
            ? "null"
            : json_string(scene::specular_indirect_names.at(static_cast<unsigned>(plan.effective.specular_indirect))),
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
        plan.effective.reference_samples_per_frame, plan.executes(Stage::Denoise), plan.effective.mesh_light_sampling,
        plan.effective.spectral_absorption,
        scene::direct_light_sampling_names.at(static_cast<unsigned>(plan.effective.direct_light_sampling)),
        scene::direct_light_sampling_names.at(static_cast<unsigned>(plan.requested.direct_light_sampling)),
        plan.direct_sampling_fallback == FrameFallback::None ? "null" : json_string(fallback_id(plan.direct_sampling_fallback)),
        plan.integrates_paths() ? json_string(plan.path_integrator()) : "null", report.camera_entity, camera.position.x, camera.position.y,
        camera.position.z, camera.yaw, camera.pitch, camera.vertical_fov_degrees, camera.near_distance_m, camera.far_distance_m,
        camera.roll, json_string(camera.projection_kind == scene::CameraProjection::Orthographic ? "orthographic" : "perspective"),
        camera.aspect_ratio, camera.orthographic_width_m, camera.orthographic_height_m, camera.reflected_y,
        report.linear.empty() ? "null"
        : plan.requested.output != Output::Lighting && plan.requested.output != Output::PathReference
            ? json_path(outputs[static_cast<unsigned>(plan.requested.output)].file_stem)
        : plan.effective.indirect_debug != IndirectDebug::None
            ? json_string(indirect_view_names.at(static_cast<unsigned>(plan.effective.indirect_debug)))
            : json_string(samples ? "raw_path_radiance" : "composited_scene_radiance"),
        samples ? json_string("pixel_sample_hash_v1") : "null", json_path(report.display), json_path(report.linear),
        json_path(report.entity_ids), plan.requested.frame_generation, plan.effective.frame_generation,
        plan.generation_fallback == FrameFallback::None ? "null" : json_string(fallback_id(plan.generation_fallback)));
    if (plan.effective.indirect_debug == IndirectDebug::ShadowVisibility)
        out << "         \"debug_light_slot\": " << plan.effective.debug_light << ",\n";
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
    out << R"("mesh_payloads": [)";
    bool comma = false;
    for (auto const& mesh : report.footprints.meshes) {
        if (comma)
            out << ',';
        comma = true;
        out << std::format(
            R"({{"name":{},"vertices":{},"triangles":{},"stride":{},"vertex_bytes":{},"index_bytes":{},"coverage_bytes":{}}})",
            json_string(mesh.name), mesh.vertices, mesh.triangles, mesh.stride, mesh.vertex_bytes, mesh.index_bytes, mesh.coverage_bytes);
    }
    out << R"(], "texture_payloads": [)";
    comma = false;
    for (auto const& t : report.footprints.textures) {
        if (comma)
            out << ',';
        comma = true;
        auto const stream = t.stream ? std::format(R"({{"requested_mip":{},"admitted_mip":{},"resident_mip":{}}})", t.stream->requested,
                                                   t.stream->admitted, t.stream->resident)
                                     : "null";
        out << std::format(
            R"({{"slot":{},"width":{},"height":{},"dxgi_format":{},"levels":{},"first_mip":{},"mapped_tiles":{},"encoded_bytes":{},"payload_bytes":{},"fallback_bytes":{},"stream":{},"pin_reason":{}}})",
            t.slot, t.width, t.height, t.format, t.levels, t.first_mip, t.mapped_tiles, t.encoded_bytes, t.payload_bytes, t.fallback_bytes,
            stream, t.pin == renderer::MaterialMipPin::None ? "null" : json_string(renderer::material_mip_pin_label(t.pin).id));
    }
    out << "],";

    out << std::format("    \"pending_at_publication\": {},\n", report.pending_at_publication);
    out << std::format("    \"interactive_publication\": {}, \"publication_ms\": {},\n", report.interactive_publication,
                       report.publication_ms);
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
        "                 \"ray_tlas_upload_bytes\": {}, \"ray_instance_upload_bytes\": {}, \"ray_surface_row_upload_bytes\": {},\n"
        "                 \"material_bindings_generated\": {}, \"ray_gpu_dispatches\": {}, \"ray_gpu_topology_bytes\": {}, \"ray_gpu_scratch_bytes\": {}, \"ray_node_upload_bytes\": {},\n"
        "                 \"ray_gpu_meshes\": {}, \"ray_gpu_refit_meshes\": {}, \"ray_gpu_fallback_meshes\": {},\n"
        "                 \"ray_atlas_single_leaves\": {}, \"ray_atlas_binary_fallbacks\": {},\n"
        "                 \"ray_atlas_node_bytes\": {}, \"ray_atlas_triangle_bytes\": {},\n"
        "                 \"ray_blas_triangle_order_bytes\": {}, \"ray_atlas_triangle_directory_bytes\": {},\n"
        "                 \"ray_static_atlas_uploaded\": {}, \"ray_deformed_atlas_uploaded\": {}}},\n",
        uploads.mesh_uploads, uploads.texture_uploads, uploads.instance_bytes, uploads.ray_tlas_rebuilt, uploads.ray_blas_uploaded,
        uploads.ray_tlas_refitted, uploads.ray_tlas_quality_rebuilt, uploads.ray_blas_builds, uploads.ray_blas_refits,
        uploads.ray_deformed_triangles, uploads.ray_blas_background, uploads.ray_blas_pending, uploads.ray_atlas_meshes,
        uploads.ray_atlas_pending, uploads.ray_atlas_background, uploads.ray_tlas_upload_bytes, uploads.ray_instance_upload_bytes,
        uploads.ray_surface_row_upload_bytes, uploads.material_bindings_generated, uploads.ray_gpu_dispatches,
        uploads.ray_gpu_topology_bytes, uploads.ray_gpu_scratch_bytes, uploads.ray_node_upload_bytes, uploads.ray_gpu_meshes,
        uploads.ray_gpu_refit_meshes, uploads.ray_gpu_fallback_meshes, uploads.ray_atlas_single_leaves, uploads.ray_atlas_binary_fallbacks,
        uploads.ray_atlas_node_bytes, uploads.ray_atlas_triangle_bytes, uploads.ray_blas_triangle_order_bytes,
        uploads.ray_atlas_triangle_directory_bytes, uploads.ray_static_atlas_uploaded, uploads.ray_deformed_atlas_uploaded);
    const auto& staging = report.staging;
    out << std::format(
        "     \"upload_staging\": {{\"staged_bytes\": {}, \"reusable_capacity_bytes\": {},\n"
        "                         \"reusable_allocations\": {}, \"reuses\": {},\n"
        "                         \"transient_allocations\": {}, \"deferred_resources\": {}, \"copy_submissions\": {}, \"copy_bytes\": {}, \"copy_fallbacks\": {}}},\n"
        "     \"captures\": [\n",
        staging.staged_bytes, staging.reusable_capacity_bytes, staging.reusable_allocations, staging.reuses, staging.transient_allocations,
        staging.deferred_resources, staging.copy_submissions, staging.copy_bytes, staging.copy_fallbacks);
    for (std::size_t index = 0; index < report.captures.size(); ++index) {
        write_frame(out, report.captures[index]);
        out << (index + 1 == report.captures.size() ? "\n" : ",\n");
    }
    out << "     ]}";
}
} // namespace

void write_capture_report(std::ostream& out, const CaptureReport& report) {
    out << "{\n  \"build\": {\"configuration\": \"" TAJS_BUILD_CONFIGURATION "\", ";
#ifdef TAJS_SOURCE_REVISION
    out << "\"commit\": \"" TAJS_SOURCE_REVISION "\", \"dirty\": " TAJS_SOURCE_DIRTY;
#else
    out << "\"commit\": null, \"dirty\": null";
#endif
    out << "},";
    out << std::format("\n  \"schema_version\": 1,\n  \"status\": \"success\",\n  \"resolution\": [{}, {}],\n"
                       "  \"timing_scope\": \"{}\",\n  \"benchmark_sun\": {},\n  \"scenes\": [\n",
                       report.width, report.height, report.camera_route ? "camera_route" : "final_frame", report.benchmark_sun);
    for (std::size_t index = 0; index < report.scenes.size(); ++index) {
        write_scene(out, report.scenes[index]);
        out << (index + 1 == report.scenes.size() ? "\n" : ",\n");
    }
    out << "  ]\n}\n";
}

} // namespace tajs::capture
