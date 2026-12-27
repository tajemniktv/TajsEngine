#include "tests/support/benchmark_metrics.h"
#include "tests/support/frame_measurement.h"

#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/frame/settings_report.h"

#include <cstdint>
#include <format>
#include <string>
#include <unordered_set>

namespace tajs::test::benchmark {
namespace {
using Json = nlohmann::json;
using renderer::CompletedRenderFrame;
using renderer::Stage;

Json elapsed(CompletedRenderFrame const& frame, bool diagnostic) {
    auto const& gpu = frame.gpu;
    require(frame.status == diagnostics::Status::Valid && gpu.status == diagnostics::Status::Valid && gpu.frequency &&
                gpu.ticks.size() == renderer::stages.size() + 1U,
            "Missing completed scene timestamps.");
    // The elapsed interval includes gaps between active stages. A stage may
    // overlap other work, so neither stage costs nor nested intervals are summed.
    auto const total = diagnostic ? static_cast<double>(gpu.ticks.back() - gpu.ticks.front()) * 1000.0 / static_cast<double>(gpu.frequency)
                                  : frame_cost(frame).total_ms;
    Json       result{{"scene", total}};
    for (unsigned i = 0; i < renderer::stages.size(); ++i) {
        auto const stage = static_cast<Stage>(i);
        if (frame.plan.executes(stage)) {
            require(frame.timings.measured(stage), "Executed stage has no valid interval.");
            result[renderer::stages[i].key] = frame.timings.stage(stage);
        }
    }
    return result;
}

void read_diagnostics(Json& counts, renderer::Renderer& view, CompletedRenderFrame const& frame) {
    if (frame.plan.has_camera_depth() && !frame.plan.effective.depth_only) {
        auto const                          ids = view.capture_surface_ids();
        std::unordered_set<scene::EntityId> visible;
        std::size_t                         pixels = 0;
        for (auto id : ids.pixels) {
            if (id) {
                ++pixels;
                visible.insert(id);
            }
        }
        counts["visible_receivers"] = visible.size();
        counts["receiver_pixels"] = pixels;
    }
    if (frame.plan.executes(Stage::ReceiverLights)) {
        auto const lists = view.capture_receiver_lights();
        auto const tiles = ((frame.render_width + 7U) / 8U) * ((frame.render_height + 7U) / 8U);
        require(lists.size() == 16ULL * tiles, "Incomplete receiver tiles.");
        std::uint64_t candidates = 0, overflow = 0;
        for (std::size_t i = 0; i < lists.size(); i += 16) {
            // Overflow invokes the full tree. It has no count in this product.
            if (lists[i] == 255U) {
                ++overflow;
            } else {
                require(lists[i] <= 15U, "Invalid receiver tile light count.");
                candidates += lists[i];
            }
        }
        counts["receiver_tiles"] = tiles;
        counts["light_candidates"] = candidates;
        counts["overflow_tiles"] = overflow;
    }
    auto const& rays = frame.ray_counters;
    if (rays.instrumented) {
        require(rays.status == diagnostics::Status::Valid && !rays.overflow, "Incomplete or overflowing ray counters.");
        for (unsigned i = 0; i < renderer::ray_counter_count; ++i) {
            counts[renderer::ray_counter_names[i]] = rays.values[i];
        }
    }
}
} // namespace

Json hardware(graphics::Device& device) {
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    auto const                            luid = device.native().GetAdapterLuid();
    graphics::check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Inspect benchmark adapter");
    graphics::check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "Find benchmark adapter");
    DXGI_ADAPTER_DESC1 description{};
    graphics::check(adapter->GetDesc1(&description), "Read benchmark adapter identity");
    require(!(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE), "Benchmark requires a hardware adapter.");
    char name[512]{};
    require(WideCharToMultiByte(CP_UTF8, 0, description.Description, -1, name, sizeof(name), nullptr, nullptr) > 0,
            "Cannot encode adapter name.");
    LARGE_INTEGER version{};
    graphics::check(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version), "Read benchmark display driver version");
    auto const v = static_cast<std::uint64_t>(version.QuadPart);
    auto const options = graphics::graphics_diagnostics_options();
    return {{"adapter", std::string(name)},
            {"adapter_luid", {luid.LowPart, luid.HighPart}},
            {"vendor_id", description.VendorId},
            {"device_id", description.DeviceId},
            {"subsystem_id", description.SubSysId},
            {"revision", description.Revision},
            {"dedicated_video_memory_bytes", description.DedicatedVideoMemory},
            {"driver", std::format("{}.{}.{}.{}", v >> 48U, (v >> 32U) & 0xffffU, (v >> 16U) & 0xffffU, v & 0xffffU)},
            {"shader_model", static_cast<unsigned>(device.capabilities().shader_model)},
            {"queue_frequency_hz", device.timestamp_frequency()},
            {"gpu_validation", device.diagnostics_status().gpu_validation},
            {"api_validation", device.diagnostics_status().api_validation},
            {"gpu_markers", options.gpu_markers},
            {"resource_events", options.resource_events},
            {"submission_counters", options.submission_counters},
            {"detailed_gpu", options.detailed_gpu},
            {"ray_counters", options.ray_counters}};
}

Json memory(graphics::Device& device) {
    auto const  snapshot = device.gpu_memory_snapshot();
    auto const& total = snapshot.total;
    require(!total.unmeasured_allocations, "GPU allocation ledger is incomplete.");
    // Ledger peaks include ranges created and released between snapshots.
    // DXGI usage is sampled, with different coverage. Never add the two.
    Json bytes{{"allocated", total.allocated_bytes},
               {"peak_allocated", total.peak_allocated_bytes},
               {"pending_retirement", total.pending_retirement_bytes},
               {"backing", snapshot.backing_bytes},
               {"staging_capacity", device.upload_staging_stats().reusable_capacity_bytes}};
    for (std::size_t i = 0; i < snapshot.subsystems.size(); ++i) {
        auto const& allocation = snapshot.subsystems[i];
        auto const  name = graphics::memory_subsystem_names[i];
        bytes[std::format("allocated.{}", name)] = allocation.allocated_bytes;
        bytes[std::format("peak_allocated.{}", name)] = allocation.peak_allocated_bytes;
        bytes[std::format("pending_retirement.{}", name)] = allocation.pending_retirement_bytes;
    }
    if (snapshot.local) {
        bytes["dxgi_local_budget"] = snapshot.local->current.budget_bytes;
        bytes["dxgi_local"] = snapshot.local->current.usage_bytes;
        bytes["dxgi_local_peak_sampled"] = snapshot.local->peak_usage_bytes;
    }
    if (snapshot.nonlocal) {
        bytes["dxgi_nonlocal"] = snapshot.nonlocal->current.usage_bytes;
        bytes["dxgi_nonlocal_peak_sampled"] = snapshot.nonlocal->peak_usage_bytes;
    }
    return bytes;
}

Json settings(CompletedRenderFrame const& frame) {
    auto const report = renderer::settings_report(frame.plan);
    auto       shaders = Json::object();
    for (unsigned i = 0; i < frame.stage_shaders.size(); ++i)
        if (!frame.stage_shaders[i].empty())
            shaders[renderer::stages[i].key] = frame.stage_shaders[i];
    return {{"stage_shaders", std::move(shaders)},
            {"authored_settings", Json::parse(report.authored)},
            {"view_overrides", Json::parse(report.view_overrides)},
            {"requested_settings", Json::parse(report.requested)},
            {"capabilities", Json::parse(report.capabilities)},
            {"denied_resources", Json::parse(report.denied_resources)},
            {"effective_settings", Json::parse(report.effective)},
            {"providers", Json::parse(report.providers)},
            {"fallback_reasons", Json::parse(report.fallback_reasons)},
            {"integrator", frame.integrator},
            {"shader_variant", frame.shader_variant()}};
}

Json metrics(renderer::Renderer& view, bool diagnostic) {
    auto const frame = view.latest_completed_frame();
    require(frame && frame->frame_id == view.last_recorded_frame_id() && frame->plan.available(), "No matching completed benchmark frame.");
    auto const& plan = frame->plan;
    require(!plan.effective.frame_generation, "Generated frames cannot enter the rendering sample.");
    auto const& work = frame->workload;
    auto const& pages = work.detail_pages;
    auto const& mips = work.material_mips;
    auto const& light = plan.indirect;
    Json        counts{{"instances", work.instances},
                       {"light_slots", work.lights},
                       {"lighting_triangle_draws", work.lighting_triangle_draws},
                       {"lighting_line_draws", work.lighting_line_draws},
                       {"lighting_point_draws", work.lighting_point_draws},
                       {"lighting_indirect_calls", work.lighting_indirect_draws},
                       {"lighting_fullscreen_draws", work.lighting_fullscreen_draws},
                       {"path_pixel_samples", work.pixel_samples},
                       {"mesh_pages_requested", pages.requested},
                       {"mesh_pages_admitted", pages.admitted},
                       {"mesh_pages_resident", pages.resident},
                       {"mesh_pages_retained", pages.retained},
                       {"mesh_page_loads", pages.loads},
                       {"mesh_page_uploads", pages.uploads},
                       {"mesh_page_staging_bytes", pages.staging_bytes},
                       {"mip_requests", mips.requests},
                       {"mip_pending", mips.pending},
                       {"mip_uploaded_bytes_cumulative", mips.uploaded_bytes},
                       {"shadow_dirty_views", plan.dirty_shadow_views},
                       {"shadow_updated_local_pages", plan.shadow_work.updated_pages},
                       {"shadow_redrawn_directional_pages", plan.directional_pages.redrawn},
                       {"probe_updates", light.probe_updates},
                       {"probe_queries", light.probe_queries},
                       {"probe_retained_cells", light.retained_cells},
                       {"reflection_retained_pixels", light.reflection_retained},
                       {"temporal_history_used", static_cast<unsigned>(plan.temporal_history_used)}};
    for (unsigned i = 0; i < work.submissions.size(); ++i) {
        auto const& draws = work.submissions[i];
        if (!draws.batches && !draws.gpu_counts_valid)
            continue;
        auto const prefix = std::format("geometry.{}.", renderer::stages[i].key);
        if (draws.batches) {
            counts[prefix + "batches"] = draws.batches;
            counts[prefix + "bindings"] = draws.bindings;
            counts[prefix + "direct"] = draws.direct;
            counts[prefix + "indirect"] = draws.indirect;
            counts[prefix + "primitive_base_calls"] = draws.primitive_base_calls;
            counts[prefix + "candidates"] = draws.candidates;
            counts[prefix + "direct_fallbacks"] = draws.direct_fallbacks;
        }
        if (draws.gpu_counts_valid) {
            counts[prefix + "gpu_commands"] = draws.gpu_commands;
            counts[prefix + "rejected"] = draws.rejected;
        }
    }
    auto cached = Json::array();
    for (unsigned i = 0; i < plan.passes.size(); ++i) {
        if (plan.passes[i].required && !plan.passes[i].execute) {
            cached.push_back(renderer::stages[i].key);
        }
    }
    if (diagnostic) {
        read_diagnostics(counts, view, *frame);
    }
    Json details = Json::array();
    for (auto const& d : frame->gpu_details) {
        details.push_back({{"stage", renderer::stages[static_cast<unsigned>(d.stage)].key},
                           {"label", d.label},
                           {"parent", d.parent == ~0U ? Json(nullptr) : Json(d.parent)},
                           {"ms", d.valid ? Json(d.milliseconds) : Json(nullptr)}});
    }
    return {{"gpu_details", std::move(details)},
            {"details_truncated", frame->details_truncated},
            {"gpu_ms", elapsed(*frame, diagnostic)},
            {"counters", std::move(counts)},
            {"cached_stages", std::move(cached)},
            {"settings_id", frame->render_settings_identity},
            {"render_size", {frame->render_width, frame->render_height}},
            {"output_size", {frame->display_width, frame->display_height}}};
}

Json DiagnosticPrimitives::read() const {
    auto const stats = result();
    return {{"ia_vertices", stats.IAVertices},
            {"ia_primitives", stats.IAPrimitives},
            {"vs_invocations", stats.VSInvocations},
            {"ps_invocations", stats.PSInvocations},
            {"cs_invocations", stats.CSInvocations}};
}
} // namespace tajs::test::benchmark
