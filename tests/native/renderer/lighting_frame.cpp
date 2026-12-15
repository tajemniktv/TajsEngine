#include "tests/support/benchmark_scenes.h"
#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"
#include "tests/support/lighting_route.h"

#include "engine/graphics/shaders/fsr_api.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
using namespace renderer;
using test::require;
using Provider = FrameProvider;

constexpr unsigned width = 1280, height = 720;
constexpr unsigned poses = 2U * static_cast<unsigned>(test::route::travel.size());
constexpr unsigned pixels = width * height;

scene::RenderWorldSnapshot fixture(bool outside) {
    auto world = test::route::make_world(outside);
    if (!outside) {
        // A window in the left wall lets the sun reach the panel through
        // the off-camera caster. The other room fixtures keep closed walls.
        auto& wall = world.sections.at(6);
        require(wall.id == 7, "Wrong window wall");
        auto fragment = wall;
        auto segment = [](auto& part, float y, float z, float height_m, float length_m) {
            test::set_scale(part, {.1F, height_m, length_m});
            test::set_translation(part, {-5.F, y, z});
        };
        segment(wall, 0, -6, 6, 4);
        fragment.id = 10;
        segment(fragment, 0, 1.5F, 6, 5);
        world.sections.push_back(fragment);
        fragment.id = 11;
        segment(fragment, -1.625F, -2.5F, 2.75F, 3);
        world.sections.push_back(fragment);
        fragment.id = 12;
        segment(fragment, 2.45F, -2.5F, 1.1F, 3);
        world.sections.push_back(fragment);
    }
    // Alpha-tested blades sharing one small uncompressed BGRA TGA.
    auto               mask = std::make_shared<assets::ImageAsset>();
    auto&              bytes = mask->encoded;
    constexpr unsigned side = 32;
    bytes.resize(18 + side * side * 4);
    bytes[2] = 2;
    bytes[12] = bytes[14] = side;
    bytes[16] = 32;
    bytes[17] = 0x28;
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side; ++x) {
            auto* p = bytes.data() + 18 + 4 * (y * side + x);
            p[0] = p[1] = p[2] = 255;
            p[3] = (x + y / 4) % 8 <= y / 6 ? 255 : 0;
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        auto& blade = world.sections.emplace_back(test::section(20 + i));
        test::set_scale(blade, {.78F, 1.15F, .012F});
        test::set_translation(blade, {float(i) - 1.5F, -.93F, -2.35F + .13F * float(i)});
        blade.material.base_color = {.13F, .55F, .07F};
        blade.material.base_color_texture.image = mask;
        blade.material.alpha_cutoff = .5F;
        blade.material.double_sided = true;
    }
    return world;
}

void pose(scene::RenderWorldSnapshot& world, bool outside, unsigned index) {
    // Each edit is followed by pure camera motion. The broad pan crosses
    // mesh page boundaries and keeps the left-hand caster off camera.
    constexpr std::array<float, poses / 2> yaw{0, .04F, .43F, .46F, .02F, 0};
    constexpr std::array<float, poses / 2> emission{3, 5, 2, 6, 3, 4};
    auto const                             step = index / 2;
    test::route::pose(world, outside, step);
    world.camera.yaw = yaw[step] + .006F * float(index % 2);
    world.sections[1].material.emission.x = emission[step];
}

enum class Mode {
    High,
    Cheap,
    Combined,
    Near,
    Sparse,
    SparseFsr,
    ForwardControl,
    Prediction,
    Lists,
    Maps,
    ScreenDiffuse,
    Probes,
    Specular,
    ScreenGlossy,
    NoGlossy,
    NoTaa,
    Pressure,
    NoRays,
    Fsr
};
struct Trial {
    Mode        mode;
    char const* name;
};
constexpr Trial trials[] = {{Mode::High, "high"},
                            {Mode::Cheap, "cheap"},
                            {Mode::Combined, "combined"},
                            {Mode::Near, "near-2m"},
                            {Mode::Sparse, "sparse"},
                            {Mode::SparseFsr, "sparse-fsr"},
                            {Mode::ForwardControl, "raster-primary"},
                            {Mode::Prediction, "depth-prediction"},
                            {Mode::Lists, "receiver-lists"},
                            {Mode::Maps, "maps"},
                            {Mode::ScreenDiffuse, "screen-diffuse"},
                            {Mode::Probes, "probes"},
                            {Mode::Specular, "specular-only"},
                            {Mode::ScreenGlossy, "screen-glossy"},
                            {Mode::NoGlossy, "no-glossy"},
                            {Mode::NoTaa, "no-taa"},
                            {Mode::Pressure, "pressure"},
                            {Mode::NoRays, "no-rays"},
                            {Mode::Fsr, "fsr-quality"}};

FrameOptions options(Mode mode) {
    FrameOptions frame;
    bool const   high = mode == Mode::High;
    bool const   low = mode == Mode::Pressure || mode == Mode::NoRays;
    bool const   cheap = mode == Mode::Cheap;
    bool const   sparse = mode == Mode::Sparse || mode == Mode::SparseFsr;
    frame.capture_guides = high;
    frame.ambient_occlusion = false;
    frame.temporal_antialiasing = mode != Mode::NoTaa;
    frame.fsr_quality = mode == Mode::Fsr || mode == Mode::SparseFsr ? 2U : 0U;
    frame.opaque_shading =
        !cheap && mode != Mode::ForwardControl ? tajs::scene::OpaqueShading::VisibilityBuffer : tajs::scene::OpaqueShading::ForwardControl;
    frame.gpu_occlusion_culling = !cheap;
    frame.depth_prediction = mode == Mode::Prediction ? DepthPrediction::Enabled : DepthPrediction::Off;
    frame.light_trial = mode == Mode::Lists ? AnalyticLightTrial::ReceiverClusters : AnalyticLightTrial::None;
    frame.mesh_cluster_culling = true;
    frame.mesh_page_budget_kib = low ? 16U : 2048U;
    frame.static_mesh_lod_error_pixels = .002F;
    frame.technique = cheap ? Technique::Hard : mode == Mode::Maps ? Technique::Filtered : Technique::NearRaysFarMaps;
    frame.shadow_update_budget = low ? 2U : high ? 16U : 8U;
    frame.directional_shadow_pages = true;
    frame.shadow_ray_distance_m = high ? 12.F : mode == Mode::Near || sparse ? 2.F : 4.F;
    frame.diffuse_indirect = mode == Mode::Specular        ? scene::DiffuseIndirect::Off
                             : cheap                       ? scene::DiffuseIndirect::Environment
                             : mode == Mode::ScreenDiffuse ? scene::DiffuseIndirect::ScreenSpace
                             : mode == Mode::Probes        ? scene::DiffuseIndirect::Probes
                                                           : scene::DiffuseIndirect::ScreenThenProbes;
    frame.probe_updates_per_frame = sparse ? 4U : low ? 32U : high ? 512U : 128U;
    frame.probe_spacing = 1.5F;
    frame.indirect_ray_budget = sparse ? 512U : low ? 4096U : high ? 49152U : 16384U;
    frame.specular_indirect = cheap || mode == Mode::NoGlossy ? scene::SpecularIndirect::Environment
                              : sparse                        ? scene::SpecularIndirect::RayTraced
                              : mode == Mode::ScreenGlossy    ? scene::SpecularIndirect::ScreenSpace
                                                              : scene::SpecularIndirect::ScreenThenRays;
    return frame;
}

void check_caster(graphics::Device& device, scene::RenderWorldSnapshot world, bool outside) {
    // At step 2 the emitter is behind the camera. The sun projects entity 3
    // from (-4.5, .75, -2.3) onto the panel near (0, 0, 0).
    pose(world, outside, 4);
    // Keep only sunlight and complete base cascades. A varying local
    // shadow schedule must never count as a directional visibility witness.
    world.lights.resize(1U);
    auto frame = options(Mode::Cheap);
    frame.directional_shadow_pages = false;
    frame.shadow_update_budget = 0;
    frame.temporal_antialiasing = false;
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto draw = [&](bool casts) {
        require(world.sections[2].id == 3, "Wrong shadow caster");
        world.sections[2].casts_shadows = casts;
        static_cast<void>(test::publish(viewer, world, false));
        viewer.draw(world.camera, frame);
        auto image = viewer.capture_linear();
        require(image.pixels.size() == 4 * pixels, "Invalid caster control extent");
        return image;
    };
    auto const shadowed = draw(true);
    auto const ids = viewer.capture_surface_ids();
    require(ids.pixels.size() == pixels && std::ranges::count(ids.pixels, scene::EntityId{3}) == 0, "Caster visible in shadow control");
    auto const lit = draw(false);
    require(ids.pixels == viewer.capture_surface_ids().pixels, "Caster toggle changed primary visibility");
    unsigned affected = 0;
    for (unsigned i = 0; i < pixels; ++i) {
        if (ids.pixels[i] == 1 && lit.pixels[4 * i] - shadowed.pixels[4 * i] > .001F) {
            ++affected;
        }
    }
    require(affected > 0, "Off-camera caster did not shadow the visible panel");
    std::cout << std::format("lighting {} hard_maps caster=3 receiver=1 shadowed_pixels={}\n", outside ? "exterior" : "interior", affected);
}

struct Control {
    platform::LinearImage      image;
    std::vector<unsigned char> mask;
};

using Sequence = std::array<Control, poses>;

// Use the identical native high-detail visibility masks for all comparisons,
// including reconstructed output. Separate fixed-pixel changes from a
// surface hidden by another entity at its reprojected location.
void classify(Control& control, Renderer& viewer, SurfaceIdImage& last) {
    auto ids = viewer.capture_surface_ids();
    require(ids.pixels.size() == pixels && std::ranges::count(ids.pixels, scene::EntityId{3}) == 0, "Off-camera caster entered view");
    if (last.pixels.empty()) {
        require(std::ranges::count(ids.pixels, scene::EntityId{20}) > 0, "Foliage missing from control");
    } else {
        auto motion = viewer.capture_linear(Output::MotionVectors);
        require(motion.pixels.size() == 4 * pixels, "Invalid native motion extent");
        control.mask.resize(pixels);
        for (unsigned i = 0; i < pixels; ++i) {
            auto const id = ids.pixels[i];
            control.mask[i] = id != last.pixels[i] ? 1 : 0;
            auto const* m = motion.pixels.data() + i * 4;
            if (!id || !(m[3] > 0)) {
                continue;
            }
            float const x = float(i % width) + .5F + m[0] * width;
            float const y = float(i / width) + .5F + m[1] * height;
            if (x >= 0 && x < width && y >= 0 && y < height) {
                auto const previous = last.pixels[static_cast<unsigned>(y) * width + static_cast<unsigned>(x)];
                if (previous && previous != id) {
                    control.mask[i] |= 2;
                }
            }
        }
    }
    last = std::move(ids);
}

struct Difference {
    double             absolute = 0, delta = 0, owner = 0, revealed = 0;
    unsigned           changed = 0, disoccluded = 0;
    std::vector<float> prior;

    void observe(platform::LinearImage& image, Control const& control) {
        for (unsigned i = 0; i < pixels; ++i) {
            auto const mask = control.mask.empty() ? 0 : control.mask[i];
            changed += (mask & 1) != 0;
            disoccluded += (mask & 2) != 0;
            for (unsigned c = 4 * i; c < 4 * i + 3; ++c) {
                float const  residual = image.pixels[c] - control.image.pixels[c];
                double const error = std::abs(residual);
                absolute += error;
                if (!prior.empty()) {
                    delta += std::abs(residual - prior[c]);
                }
                owner += mask & 1 ? error : 0.;
                revealed += mask & 2 ? error : 0.;
                image.pixels[c] = residual;
            }
        }
        prior = std::move(image.pixels);
    }

    void report(std::string const& tag) const {
        require(std::isfinite(absolute) && std::isfinite(delta) && changed && disoccluded, "Invalid route comparison or empty masks");
        std::cout << std::format(
            "{} quality n={} control=high mae={:.7f} delta_mae={:.7f} changed={} changed_mae={:.7f} disoccluded={} disoccluded_mae={:.7f}\n",
            tag, poses, absolute / (3. * poses * pixels), delta / (3. * (poses - 1) * pixels), changed, owner / (3. * changed), disoccluded,
            revealed / (3. * disoccluded));
    }
};

std::string label(ProviderChoice const& choice) {
    auto const  name = provider_label(choice.effective);
    std::string result;
    for (auto c : name) {
        result.push_back(c == ' ' ? '_' : static_cast<char>(c));
    }
    return result;
}

void check(CompletedRenderFrame const& frame, FrameOptions const& options, Mode mode, UpscalingStatus const& size) {
    auto const& plan = frame.plan;
    auto const& actual = plan.effective;
    bool const  fsr = options.fsr_quality != 0U;
    require(frame.status == diagnostics::Status::Valid && frame.submission.complete() && plan.available() && !plan.integrates_paths() &&
                frame.display_width == width && frame.display_height == height && !actual.frame_generation &&
                actual.fsr_quality == options.fsr_quality && plan.executes(Stage::Upscaling) == fsr &&
                plan.executes(Stage::Reconstruction) == (!fsr && options.temporal_antialiasing),
            "Wrong output or reconstruction");
    if (fsr) {
        require(size.effective_quality == 2 && !size.provider.empty() && frame.render_width == size.render_width &&
                    frame.render_height == size.render_height && frame.render_width < width && frame.render_height < height &&
                    plan.output_producer.effective == Provider::FsrUpscaling,
                "FSR Quality did not reconstruct from the provider extent");
    } else {
        require(frame.render_width == width && frame.render_height == height, "Non-native timing in native route");
    }
    require(plan.primary.effective == Provider::HardwareRaster &&
                plan.opaque_shading.effective ==
                    (options.visibility_buffer() ? Provider::VisibilityBufferSurfaces : Provider::ForwardSurfaces) &&
                actual.gpu_occlusion_culling == (options.gpu_occlusion_culling && plan.consumes_occlusion_results()) &&
                actual.mesh_cluster_culling && actual.mesh_page_budget_kib == options.mesh_page_budget_kib &&
                actual.shadow_update_budget == options.shadow_update_budget && actual.light_trial == options.light_trial &&
                plan.executes(Stage::ReceiverLights) == (mode == Mode::Lists) &&
                plan.executes(Stage::Reflections) == options.has_reflections() &&
                includes(plan.pass(Stage::Lighting).writes, FrameProduct::SpecularResponse) == options.has_reflections() &&
                includes(plan.pass(Stage::Composition).reads, FrameProduct::SpecularResponse) == options.has_reflections(),
            "Unqualified geometry, direct or glossy provider");
    auto const& work = plan.indirect;
    require(work.probe_queries + work.reflection_slots <= actual.indirect_ray_budget, "Exceeded indirect budget");
    if (mode == Mode::NoRays) {
        require(plan.visibility.fallback == FrameFallback::RaySceneUnavailable && plan.visibility.effective == Provider::FilteredShadows &&
                    plan.diffuse.fallback == FrameFallback::RaySceneUnavailable && plan.diffuse.effective == Provider::ScreenSpaceDiffuse &&
                    plan.reflections.fallback == FrameFallback::RaySceneUnavailable &&
                    plan.reflections.effective == Provider::ScreenSpaceReflections && !actual.indirect_ray_budget,
                "Missing software scene did not fall back to maps and screen space");
    } else {
        require(actual.technique == options.technique && actual.diffuse_indirect == options.diffuse_indirect &&
                    actual.specular_indirect == options.specular_indirect && plan.visibility.fallback == FrameFallback::None &&
                    plan.diffuse.fallback == FrameFallback::None && plan.reflections.fallback == FrameFallback::None,
                "Unexpected provider fallback");
    }
    // All three spot maps fit alongside the sun and four base cascades.
    // Optional detail may defer only after the primary coverage has been served.
    if (options.shadow_update_budget >= 8U) {
        require(!plan.shadow_work.deferred_views, "Directional detail displaced local coverage");
    }
    if (mode == Mode::Specular) {
        require(plan.diffuse.effective == Provider::DiffuseIndirectOff && !plan.uses_probes && !plan.pass(Stage::Probes).required &&
                    !work.probe_queries && !actual.uses_screen_diffuse() && !plan.executes(Stage::Occlusion) && work.reflection_slots,
                "Specular-only scheduled diffuse work or lost its glossy allocation");
    }
}

struct Timing {
    std::vector<double>                            gpu, wait, publish, record;
    std::array<std::vector<double>, stages.size()> passes;
    std::uint64_t                                  peak = 0, local = 0, waits = 0;
    unsigned                                       histories = 0, invalidations = 0, predictions = 0;
    std::uint64_t                                  probes = 0, slots = 0, selected = 0, deferred = 0, ray = 0, missing = 0, redraws = 0;
    std::uint64_t                                  requested = 0, resident = 0, loads = 0, staging = 0, reduced = 0;
    std::uint64_t probe_updates = 0, updated_pages = 0, over_budget = 0, invalid = 0, pending = 0, ready = 0;
    std::uint64_t directional_bytes = 0;
    unsigned      resident_pages = 0;

    void observe(CompletedRenderFrame const& frame, graphics::GpuMemorySnapshot const& memory, diagnostics::Snapshot const& events,
                 diagnostics::Tick start, diagnostics::Tick published) {
        auto const cost = test::frame_cost(frame);
        gpu.push_back(cost.total_ms);
        for (std::size_t i = 0; i < stages.size(); ++i) {
            if (frame.plan.passes[i].execute) {
                require(frame.timings.available[i], "Missing pass interval");
                passes[i].push_back(cost.pass_ms[i]);
            }
        }
        publish.push_back(diagnostics::milliseconds(start, published));
        record.push_back(static_cast<double>(frame.record_end_ns - frame.record_begin_ns) / 1e6);
        double blocked = 0;
        for (auto const& event : events.events) {
            if (event.kind == diagnostics::EventKind::CpuWait && event.thread == diagnostics::thread_id() && event.begin >= start &&
                diagnostics::text_view(event.label) == "GPU.Fence.CpuWait") {
                blocked += diagnostics::milliseconds(event.begin, event.end);
                ++waits;
            }
        }
        wait.push_back(blocked);
        peak = std::max(peak, memory.total.allocated_bytes);
        if (memory.local) {
            local = std::max(local, memory.local->current.usage_bytes);
        }
        auto const& plan = frame.plan;
        histories += plan.temporal_history_used;
        invalidations += plan.lighting_history_invalidated;
        predictions += plan.effective.depth_prediction == DepthPrediction::Enabled;
        probes += plan.indirect.probe_queries;
        probe_updates += plan.indirect.probe_updates;
        resident_pages = std::max(resident_pages, plan.shadow_work.resident_pages);
        updated_pages += plan.shadow_work.updated_pages;
        over_budget += plan.shadow_work.over_budget_views;
        invalid += plan.directional_pages.invalid;
        pending += plan.directional_pages.pending;
        ready += plan.directional_pages.ready;
        directional_bytes = std::max(directional_bytes, plan.directional_pages.bytes);
        slots += plan.indirect.reflection_slots;
        selected += plan.shadow_work.selected_views;
        deferred += plan.shadow_work.deferred_views;
        ray += plan.shadow_work.ray_views;
        missing += plan.shadow_work.missing_views;
        redraws += plan.directional_pages.redrawn;
        auto const& pages = frame.workload.detail_pages;
        requested += pages.requested;
        resident += pages.resident;
        loads += pages.loads;
        staging += pages.staging_bytes;
        reduced += pages.fallback == MeshPageFallback::DetailBudget;
    }

    void report(std::string const& tag, Mode mode, graphics::GpuMemorySnapshot const& memory, std::uint64_t resets) const {
        using test::percentile;
        require(requested && peak, "No page requests or tracked device allocations");
        if (mode == Mode::Pressure || mode == Mode::NoRays) {
            require(reduced && resident < requested && deferred &&
                        (mode == Mode::Pressure ? ray == deferred && !missing : missing == deferred && !ray),
                    "Budget pressure must exercise detail and shadow fallback");
        } else {
            require(!missing && requested == resident, "Unexpected page or shadow coverage loss");
        }
        if (mode == Mode::Combined) {
            require(probes && slots && !predictions, "Combined route lost coordinated work");
        }
        if (mode == Mode::Prediction) {
            require(predictions != 0, "Previous-depth variant never executed");
        }
        std::cout << std::format(
            "{} timing n={} warm={} gpu_median_ms={:.4f} gpu_p95_ms={:.4f} gpu_p99_ms={:.4f} "
            "publish_median_ms={:.4f} record_median_ms={:.4f} fence_wait_median_ms={:.4f} fence_wait_p95_ms={:.4f} waits={} "
            "sampled_alloc_peak_B={} sampled_dxgi_local_peak_B={} cumulative_device_lifetime_peak_B={} unmeasured_allocations={}\n",
            tag, gpu.size(), poses, percentile(gpu, .5), percentile(gpu, .95), percentile(gpu, .99), percentile(publish, .5),
            percentile(record, .5), percentile(wait, .5), percentile(wait, .95), waits, peak, local ? std::to_string(local) : "na",
            memory.total.peak_allocated_bytes, memory.total.unmeasured_allocations);
        std::cout << std::format(
            "{} totals resident={} requested={} loads={} staging_B={} detail_budget_frames={} selected={} deferred={} "
            "ray_views={} missing={} directional_redraws={} probe_rays={} glossy_slots={} taa_reused={} lighting_invalidations={} fsr_resets={} predicted={}\n",
            tag, resident, requested, loads, staging, reduced, selected, deferred, ray, missing, redraws, probes, slots, histories,
            invalidations, resets, predictions);
        std::cout << std::format(
            "{} shadows local_resident_peak_pages={} local_updated_pages={} over_budget_views={} directional_invalid_sum={} "
            "directional_pending_sum={} directional_ready_sum={} directional_peak_B={} probe_updates={} detail_fallback={} "
            "local_shadow_fallback={}\n",
            tag, resident_pages, updated_pages, over_budget, invalid, pending, ready, directional_bytes, probe_updates,
            reduced ? "detail_budget" : "none",
            missing ? "update_budget_no_ray_scene"
            : ray   ? "update_budget_ray_replacement"
                    : "none");
        std::cout << tag << " pass_median_ms_with_execution_count";
        for (std::size_t i = 0; i < stages.size(); ++i) {
            if (!passes[i].empty()) {
                std::cout << std::format(" {}={:.4f}/{}", stages[i].key, percentile(passes[i], .5), passes[i].size());
            }
        }
        std::cout << std::endl;
    }
};

bool replay(graphics::Device& device, scene::RenderWorldSnapshot world, bool outside, Trial trial, unsigned samples, Sequence& control,
            bool counters = false) {
    auto const mode = trial.mode;
    auto const frame = options(mode);
    auto const tag = std::format("lighting {} {}", outside ? "exterior" : "interior", trial.name);
    SCOPED_TRACE(tag);
    auto settings = graphics::graphics_diagnostics_options();
    settings.ray_counters = counters;
    graphics::configure_graphics_diagnostics(settings);
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    Difference     errors;
    SurfaceIdImage last;
    Timing         timing;
    std::uint64_t  cursor = 0, frames = 0, eligible = 0, issued = 0, resets = 0;
    for (unsigned i = 0; i < poses + samples; ++i) {
        SCOPED_TRACE(i);
        auto const index = i % poses;
        pose(world, outside, index);
        if (i == poses) {
            auto const cut = diagnostics::recorder().publication_cut();
            cursor = cut.event_sequence;
            frames = cut.frame_sequence;
            resets = viewer.upscaling_status().resets;
        }
        auto const start = diagnostics::now();
        if (index % 2 == 0) {
            static_cast<void>(test::publish(viewer, world, mode != Mode::NoRays && frame_needs_ray_scene(frame)));
        }
        viewer.camera_moved();
        auto const published = diagnostics::now();
        viewer.draw(world.camera, frame);
        auto const current = viewer.latest_completed_frame();
        require(current && current->frame_id == viewer.last_recorded_frame_id(), "Missing frame completion");
        auto const& plan = current->plan;
        auto const& size = viewer.upscaling_status();
        if (!i && frame.fsr_quality && !size.effective_quality) {
            std::cout << tag << " skipped fallback=" << label(plan.output_producer) << " reason=" << size.unavailable_reason << '\n';
            return false;
        }
        if (!i && mode == Mode::Lists && !plan.executes(Stage::ReceiverLights)) {
            std::cout << tag << " skipped reason=receiver_lists_unsupported_or_storage_denied\n";
            return false;
        }
        check(*current, frame, mode, size);
        if (counters) {
            auto const& work = plan.indirect;
            require(current->ray_counters.instrumented && !current->ray_counters.overflow && work.reflection_requests &&
                        work.reflection_queries && *work.reflection_queries <= work.reflection_slots,
                    "Incomplete glossy query counters");
            eligible += *work.reflection_requests;
            issued += *work.reflection_queries;
        } else if (i < poses) {
            // Readbacks are confined to the untimed first lap.
            if (!i) {
                auto const& e = plan.effective;
                std::cout << std::format(
                    "{} plan internal={}x{} output={}x{} primary={} opaque={} shadows={} diffuse={} glossy={} resolve={} "
                    "fsr={} provider=\"{}\" page_KiB={} shadow_views={} ray_distance_m={} probe_updates={} indirect_limit={} "
                    "ray_fallback={} luid={:08x}{:08x} settings={:016x}\n",
                    tag, current->render_width, current->render_height, width, height, label(plan.primary), label(plan.opaque_shading),
                    label(plan.visibility), label(plan.diffuse), label(plan.reflections), label(plan.output_producer),
                    size.effective_quality, size.provider, e.mesh_page_budget_kib, e.shadow_update_budget, e.shadow_ray_distance_m,
                    e.probe_updates_per_frame, e.indirect_ray_budget,
                    plan.visibility.fallback == FrameFallback::RaySceneUnavailable ? "scene_unavailable" : "none",
                    current->adapter_luid_high, current->adapter_luid_low, current->render_settings_identity);
            }
            auto image = viewer.capture_linear();
            require(image.width == width && image.height == height && image.pixels.size() == 4 * pixels, "Invalid reconstructed extent");
            if (mode == Mode::High) {
                require(std::ranges::all_of(image.pixels, [](float x) { return std::isfinite(x); }), "Nonfinite control image");
                classify(control[i], viewer, last);
                control[i].image = std::move(image);
            } else {
                errors.observe(image, control[i]);
            }
        } else {
            auto const events = diagnostics::recorder().snapshot(cursor, frames);
            require(events.events.size() == events.event_cursor - cursor, "CPU wait history overrun");
            timing.observe(*current, device.gpu_memory_snapshot(), events, start, published);
            cursor = events.event_cursor;
            frames = events.frame_cursor;
        }
    }
    if (counters) {
        require(issued && issued <= eligible, "No software glossy work");
        std::cout << std::format("{} instrumented n={} eligible={} issued={}\n", tag, poses, eligible, issued);
        return true;
    }
    if (mode != Mode::High) {
        errors.report(tag);
    }
    if (samples) {
        if (outside && mode == Mode::Combined) {
            require(timing.loads && timing.staging, "Exterior motion did not stream detail");
        }
        timing.report(tag, mode, device.gpu_memory_snapshot(), viewer.upscaling_status().resets - resets);
    }
    return true;
}

std::string environment(char const* name) {
    char*       value = nullptr;
    std::size_t length = 0;
    require(_dupenv_s(&value, &length, name) == 0, "Reading route environment");
    std::unique_ptr<char, decltype(&std::free)> owned(value, std::free);
    return value ? value : "";
}

void run(bool outside) {
    graphics::Device device(test::validation());
    auto const       saved = graphics::graphics_diagnostics_options();
    if (!device.timestamp_frequency() || !saved.gpu_timestamps || device.diagnostics_status().gpu_validation ||
        !diagnostics::recorder().scopes_enabled()) {
        GTEST_SKIP() << "Requires CPU wait scopes and direct queue timestamps without GPU validation.";
    }
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved;
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore{saved};

    auto const filter = environment("TAJS_LIGHTING_FRAME_MODE");
    bool const evidence = environment("TAJS_LIGHTING_FRAME_EVIDENCE") == "1";
    if (evidence && device.diagnostics_status().api_validation) {
        GTEST_SKIP() << "Evidence timings require API validation disabled.";
    }
    require(filter.empty() || std::ranges::any_of(trials, [&](Trial trial) { return filter == trial.name; }),
            "Unknown TAJS_LIGHTING_FRAME_MODE");
    std::cout << std::format("lighting {} scope=offscreen presentation=none generation=off vFov=48 near_m=0.05 far_m=30 poses={} "
                             "sampling={} api_validation={} execution=wait streaming=mesh_pages\n",
                             outside ? "exterior" : "interior", poses, evidence ? "evidence" : "smoke",
                             device.diagnostics_status().api_validation);
    auto const world = fixture(outside);
    check_caster(device, world, outside);
    Sequence control;
    for (auto trial : trials) {
        bool const selected = filter.empty() || filter == trial.name;
        if (!selected && trial.mode != Mode::High) {
            continue;
        }
        if (options(trial.mode).fsr_quality && !graphics::FsrApi::instance().available()) {
            if (!filter.empty()) {
                GTEST_SKIP() << graphics::FsrApi::instance().error();
            }
            std::cout << "lighting fsr-quality skipped reason=" << graphics::FsrApi::instance().error() << '\n';
            continue;
        }
        if (!replay(device, world, outside, trial, selected ? poses * (evidence ? 9U : 1U) : 0U, control)) {
            if (!filter.empty()) {
                GTEST_SKIP() << trial.name << " unavailable on this device. See the reported fallback.";
            }
            continue;
        }
        if (trial.mode == Mode::Combined || trial.mode == Mode::Specular || trial.mode == Mode::Pressure || trial.mode == Mode::Sparse ||
            trial.mode == Mode::SparseFsr) {
            replay(device, world, outside, trial, 0U, control, true);
        }
    }
}

constexpr unsigned reference_width = 128, reference_height = 72;
static_assert(reference_width * height == reference_height * width);

platform::LinearImage capture_static(graphics::Device& device, scene::RenderWorldSnapshot const& world, FrameOptions frame,
                                     std::string const& tag, platform::LinearImage* halfway = nullptr) {
    SCOPED_TRACE(tag);
    bool const independent = frame.output == Output::PathReference;
    bool const path = independent || frame.path_transport;
    frame.temporal_antialiasing = false;
    frame.static_mesh_lod_error_pixels = 0;
    frame.mesh_page_budget_kib = 0;
    frame.mesh_cluster_culling = false;

    Renderer viewer(device, test::shader_assets());
    viewer.resize(reference_width, reference_height);
    static_cast<void>(test::publish(viewer, world, frame_needs_ray_scene(frame)));
    // Equal static history for lighting providers and two equal blocks of path samples.
    constexpr unsigned draws = 8;
    for (unsigned i = 1; i <= draws; ++i) {
        viewer.draw(world.camera, frame);
        if (path) {
            require(viewer.path_samples() == i * 4U, "Unexpected path accumulation or history reset");
        }
        if (halfway && i == draws / 2) {
            *halfway = viewer.capture_linear(Output::PathReference);
        }
    }
    auto const current = viewer.latest_completed_frame();
    require(current && current->frame_id == viewer.last_recorded_frame_id() && current->status == diagnostics::Status::Valid &&
                current->submission.complete() && current->render_width == reference_width && current->render_height == reference_height,
            "Incomplete or resized static capture");
    auto const& plan = current->plan;
    auto const& actual = plan.effective;
    require(plan.available() && plan.integrates_paths() == path && !actual.temporal_antialiasing && !actual.fsr_quality &&
                !actual.static_mesh_lod_error_pixels && !actual.mesh_cluster_culling && !actual.terrain_cell_proxies &&
                current->workload.detail_pages.fallback == MeshPageFallback::None,
            "Unexpected reconstruction or geometry reduction");
    if (path) {
        require(plan.output_producer.effective == Provider::PathIntegration && plan.executes(Stage::Surface) == !independent &&
                    plan.path_uses_surface() == !independent && plan.output_product == FrameProduct::ReferenceRadiance &&
                    !actual.reference_denoise && actual.direct_light_sampling == scene::DirectLightSampling::Exhaustive &&
                    actual.mesh_light_sampling && actual.reference_bounces == 3 && current->path_samples_total == 32,
                "Expected raw exhaustive path transport with mesh lights");
    } else {
        require(plan.primary.effective == Provider::HardwareRaster &&
                    plan.opaque_shading.effective ==
                        (frame.visibility_buffer() ? Provider::VisibilityBufferSurfaces : Provider::ForwardSurfaces) &&
                    actual.technique == frame.technique && actual.diffuse_indirect == frame.diffuse_indirect &&
                    actual.specular_indirect == frame.specular_indirect && plan.visibility.fallback == FrameFallback::None &&
                    plan.diffuse.fallback == FrameFallback::None && plan.reflections.fallback == FrameFallback::None,
                "Unexpected static lighting fallback");
    }
    std::cout << std::format(
        "{} extent={}x{} geometry=source draws={} primary={} opaque={} visibility={} diffuse={} reflections={} output={}{}\n", tag,
        current->render_width, current->render_height, draws, label(plan.primary), label(plan.opaque_shading), label(plan.visibility),
        label(plan.diffuse), label(plan.reflections), label(plan.output_producer),
        path ? " spp=32 bounces=3 direct=exhaustive mesh_lights=on denoise=off" : "");
    auto image = viewer.capture_linear(path ? Output::PathReference : Output::Lighting);
    require(image.width == reference_width && image.height == reference_height, "Wrong static image extent");
    return image;
}

void compare_static(std::string const& tag, platform::LinearImage const& image, platform::LinearImage const& reference) {
    constexpr unsigned count = reference_width * reference_height;
    require(image.pixels.size() == count * 4 && reference.pixels.size() == count * 4, "Missing linear RGBA data");
    double energy = 0, target = 0, error = 0;
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned c = 4 * i; c < 4 * i + 3; ++c) {
            double const a = image.pixels[c], b = reference.pixels[c];
            energy += a;
            target += b;
            error += std::abs(a - b);
        }
    }
    require(std::isfinite(error) && energy > 0 && target > 0, "Invalid or black static radiance");
    // Different transport approximations have no expected equality threshold.
    std::cout << std::format("{} linear_rgb_mae={:.8f} mean_rgb={:.8f} target_mean_rgb={:.8f} energy_ratio={:.6f}\n", tag,
                             error / (3 * count), energy / (3 * count), target / (3 * count), energy / target);
}

TEST(RendererLightingFrameHardware, SettledCameraHistory) {
    graphics::Device device(test::validation());
    auto             world = fixture(false);
    pose(world, false, 0);
    Renderer viewer(device, test::shader_assets());
    viewer.resize(reference_width, reference_height);
    auto const frame = options(Mode::Combined);
    static_cast<void>(test::publish(viewer, world, true));
    for (unsigned i = 0; i < 8; ++i) {
        viewer.draw(world.camera, frame);
        auto const& plan = viewer.frame_plan();
        ASSERT_TRUE(plan.uses_probes && plan.executes(Stage::Reconstruction));
        if (plan.indirect.probe_updates) {
            EXPECT_TRUE(plan.lighting_history_invalidated);
            EXPECT_FALSE(plan.temporal_history_used);
        }
    }
    ASSERT_FALSE(viewer.probes_pending());
    ASSERT_TRUE(viewer.frame_plan().temporal_history_used);
    auto const revision = viewer.world_revision();
    world.camera.yaw += .0001F;
    viewer.camera_moved();
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.world_revision(), revision);
    EXPECT_FALSE(viewer.frame_plan().lighting_history_invalidated);
    EXPECT_TRUE(viewer.frame_plan().temporal_history_used);
    world.sections[1].material.emission.x = 0;
    static_cast<void>(test::publish(viewer, world, true));
    viewer.draw(world.camera, frame);
    EXPECT_FALSE(viewer.frame_plan().temporal_history_used);
    EXPECT_GT(viewer.frame_plan().indirect.probe_updates, 0U);
}

TEST(RendererLightingFrameHardware, ReferenceLighting) {
    graphics::Device device(test::validation());
    FrameOptions     path;
    path.output = Output::PathReference;
    path.ambient_occlusion = false;
    path.reference_samples = 32;
    path.reference_samples_per_frame = 4;
    path.reference_bounces = 3;
    path.mesh_light_sampling = true;
    auto interactive = path;
    interactive.output = Output::Lighting;
    interactive.path_transport = true;
    interactive.opaque_shading = tajs::scene::OpaqueShading::VisibilityBuffer;
    for (bool outside : {false, true}) {
        auto world = fixture(outside);
        for (unsigned index : {0U, 4U, 10U}) {
            pose(world, outside, index);
            auto const tag = std::format("lighting {} pose={} ", outside ? "exterior" : "interior", index);
            SCOPED_TRACE(tag);
            platform::LinearImage first;
            auto const            reference = capture_static(device, world, path, tag + "reference", &first);
            // Recover the second block from the cumulative mean. This measures
            // finite-budget drift, not an independent estimate of convergence.
            auto second = reference;
            require(first.pixels.size() == reference.pixels.size(), "Missing reference midpoint");
            for (std::size_t i = 0; i < second.pixels.size(); ++i) {
                second.pixels[i] = 2.F * reference.pixels[i] - first.pixels[i];
            }
            compare_static(tag + "split_17_32_vs_1_16", second, first);
            auto const compare = [&](FrameOptions frame, std::string const& name) {
                auto const image = capture_static(device, world, frame, tag + name);
                compare_static(tag + name + " vs=reference", image, reference);
            };
            compare(options(Mode::Cheap), "cheap");
            compare(options(Mode::Combined), "combined");
            compare(interactive, "interactive");
        }
    }
}

TEST(RendererLightingFrameHardware, Interior) { run(false); }
TEST(RendererLightingFrameHardware, Exterior) { run(true); }

// Keep the expensive route matrix outside the ordinary lighting smoke tests.
TEST(RendererLightingFrameHardware, FusionComparison) {
    if (environment("TAJS_FUSION_EVIDENCE") != "1")
        GTEST_SKIP() << "Set TAJS_FUSION_EVIDENCE=1 to collect the native 1080p resolve comparison.";
    graphics::Device device(test::validation());
    auto const       settings = graphics::graphics_diagnostics_options();
    if (!device.timestamp_frequency() || !settings.gpu_timestamps || settings.ray_counters || device.diagnostics_status().api_validation)
        GTEST_SKIP() << "Needs direct queue timestamps without validation or ray instrumentation.";
    constexpr unsigned   w = 1920, h = 1080;
    constexpr std::array methods{"fused", "split", "forward"};
    for (std::string_view name :
         {"directional", "layered", "many-overlap-raster", "interior", "exterior", "interior-motion", "exterior-motion"}) {
        SCOPED_TRACE(name);
        bool const outside = name.starts_with("exterior");
        bool const room = outside || name.starts_with("interior");
        bool const moving = name.ends_with("-motion");
        auto       source = room ? test::benchmark::Fixture{.world = fixture(outside), .frame = options(Mode::Cheap), .name = name}
                                 : test::benchmark::make_fixture(name);
        source.frame.temporal_antialiasing = moving;
        if (room)
            pose(source.world, outside, 0);
        std::vector<platform::LinearImage> reference;
        for (unsigned repeat = 0; repeat < 3; ++repeat) {
            // Rotate the method order so every variant runs first once.
            for (unsigned slot = 0; slot < methods.size(); ++slot) {
                unsigned const mode = (slot + repeat) % 3U;
                SCOPED_TRACE(methods[mode]);
                auto world = source.world;
                auto frame = source.frame;
                frame.opaque_shading = mode == 2 ? scene::OpaqueShading::ForwardControl : scene::OpaqueShading::VisibilityBuffer;
                frame.split_material_trial = mode == 1;
                Renderer view(device, test::shader_assets());
                view.resize(w, h);
                std::vector<double>                            total;
                std::array<std::vector<double>, stages.size()> passes;
                std::uint64_t                                  triangles = 0, fullscreen = 0;
                double                                         error = 0, energy = 0, peak = 0;
                for (unsigned i = 0; i < 4 * poses; ++i) {
                    unsigned const index = i % poses;
                    if (moving)
                        pose(world, outside, index);
                    if (i == 0 || (moving && index % 2 == 0))
                        static_cast<void>(test::publish(view, world, frame_needs_ray_scene(frame)));
                    if (moving)
                        view.camera_moved();
                    view.draw(world.camera, frame);
                    auto const result = view.latest_completed_frame();
                    ASSERT_TRUE(result && result->frame_id == view.last_recorded_frame_id());
                    auto const& plan = result->plan;
                    ASSERT_TRUE(plan.available() && plan.primary.effective == Provider::HardwareRaster);
                    ASSERT_EQ(plan.effective.opaque_shading, frame.opaque_shading);
                    ASSERT_EQ(plan.compact_material, mode != 2);
                    ASSERT_EQ(plan.executes(Stage::MaterialResolve), frame.split_material_trial);
                    ASSERT_EQ(plan.effective.temporal_antialiasing, moving);
                    ASSERT_EQ(result->render_width, w);
                    ASSERT_EQ(result->render_height, h);
                    if (i < poses) {
                        // Compare every moving pose once outside the timed interval.
                        if (repeat || (!moving && i))
                            continue;
                        auto image = view.capture_linear();
                        ASSERT_EQ(image.pixels.size(), w * h * 4U);
                        if (!mode)
                            reference.push_back(std::move(image));
                        auto const& target = reference.at(index).pixels;
                        for (std::size_t p = 0; p < target.size(); ++p) {
                            if (p % 4U == 3U)
                                continue;
                            double const delta = mode ? double(image.pixels[p]) - target[p] : 0.;
                            error += delta * delta;
                            energy += double(target[p]) * target[p];
                            peak = std::max(peak, std::abs(delta));
                        }
                        continue;
                    }
                    auto const cost = test::frame_cost(*result);
                    total.push_back(cost.total_ms);
                    for (unsigned j = 0; j < stages.size(); ++j)
                        if (plan.executes(static_cast<Stage>(j)))
                            passes[j].push_back(cost.pass_ms[j]);
                    triangles += result->workload.lighting_triangle_draws;
                    fullscreen += result->workload.lighting_fullscreen_draws;
                }
                std::cout << std::format("fusion {} {} repeat={} 1920x1080 taa={} lights={} triangle_draws={} fullscreen_draws={}", name,
                                         methods[mode], repeat, moving, world.lights.size(), triangles, fullscreen);
                if (!repeat) {
                    ASSERT_TRUE(std::isfinite(error) && std::isfinite(energy) && energy > 0);
                    auto const relative = std::sqrt(error / energy);
                    std::cout << std::format(" linear_rmse_relative={} peak={}", relative, peak);
                    // Forward rasterization can choose another shadow texel at boundaries.
                    if (mode == 1)
                        EXPECT_LE(relative, 2.e-6);
                }
                auto report = [](std::string_view label, std::vector<double> const& times) {
                    if (!times.empty())
                        std::cout << std::format(" {}={:.5f}/{:.5f}/{}", label, test::percentile(times, .5), test::percentile(times, .95),
                                                 times.size());
                };
                report("frame", total);
                for (unsigned j = 0; j < stages.size(); ++j)
                    report(stages[j].key, passes[j]);
                std::cout << '\n';
            }
        }
    }
}
} // namespace
