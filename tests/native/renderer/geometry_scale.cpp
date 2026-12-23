#include "tests/support/frame_measurement.h"
#include "tests/support/environment.h"
#include "engine/platform/png.h"
#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/render_fixture.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/scene/geometry_fixture.h"

#include <bit>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <format>
#include <iostream>
#include <map>
#include <numeric>
#include <unordered_set>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using Group = graphics::MemorySubsystem;

// Run explicitly on a private Lab asset. Preserve the evaluated triangles
// and placements, isolate their cost from image residency and animation.
TEST(RendererGeometryScaleGpu, DISABLED_LabIndexedReplacement) {
    wchar_t*    raw = nullptr;
    std::size_t length = 0;
    ASSERT_EQ(_wdupenv_s(&raw, &length, L"TAJS_DEMAND_SCENE"), 0);
    std::unique_ptr<wchar_t, decltype(&std::free)> path(raw, std::free);
    ASSERT_TRUE(path);
    std::size_t full = 0;
    ASSERT_EQ(getenv_s(&full, nullptr, 0, "TAJS_GEOMETRY_FULL"), 0);
    auto world = test::world();
    world.lights.front().properties.shadows = true;
    std::size_t source_faces = 0, selected_faces = 0, source_bytes = 0, largest = 0;
    {
        auto const                                   opened = scene::open_scene(path.get());
        auto const                                   extracted = scene::extract_render_world(opened.document, opened.assets);
        std::unordered_set<assets::MeshAsset const*> seen, selected;
        for (auto row : extracted.sections) {
            if (!row.mesh || row.mesh->topology != assets::MeshTopology::Triangles || row.mesh->indices.empty())
                continue;
            auto const count = row.mesh->indices.size() / 3;
            if (seen.insert(row.mesh.get()).second) {
                source_faces += count;
                // Bound the *expanded control* as well as the candidate.
                if (full || selected_faces + count <= 1500000) {
                    selected_faces += count;
                    selected.insert(row.mesh.get());
                    source_bytes += row.mesh->vertices.size() * sizeof(assets::MeshVertex) + row.mesh->indices.size() * sizeof(unsigned);
                }
            }
            if (!selected.contains(row.mesh.get()))
                continue;
            row.material = {};
            row.material.double_sided = true;
            row.casts_shadows = true;
            row.bounds = test::bounds(row);
            if (world.sections.empty())
                world.bounds = row.bounds;
            else {
                auto& lo = world.bounds.min;
                auto& hi = world.bounds.max;
                auto  a = row.bounds.min, b = row.bounds.max;
                lo = {std::min(lo.x, a.x), std::min(lo.y, a.y), std::min(lo.z, a.z)};
                hi = {std::max(hi.x, b.x), std::max(hi.y, b.y), std::max(hi.z, b.z)};
                if (row.mesh->indices.size() > world.sections[largest].mesh->indices.size())
                    largest = world.sections.size();
            }
            world.sections.push_back(std::move(row));
        }
    }
    ASSERT_FALSE(world.sections.empty());
    auto const lo = world.bounds.min, hi = world.bounds.max;
    auto const extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    ASSERT_GT(extent, 0.F);
    auto& eye = world.camera;
    eye = {};
    eye.vertical_fov_degrees = 60;
    eye.position = {(lo.x + hi.x) * .5F, (lo.y + hi.y) * .5F, lo.z - extent};
    eye.far_distance_m = extent * 5;
    eye.near_distance_m = extent * .001F;
    auto edited = world;
    auto replacement = std::make_shared<assets::MeshAsset>(*world.sections.at(largest).mesh);
    for (auto& vertex : replacement->vertices)
        vertex.position.x += .001F * extent;
    replacement->min.x += .001F * extent;
    replacement->max.x += .001F * extent;
    for (auto& row : edited.sections)
        if (row.mesh == world.sections.at(largest).mesh) {
            row.mesh = replacement;
            row.bounds = test::bounds(row);
        }
    edited.bounds.max.x += .001F * extent;
    std::cout << std::format("source_faces={} included={} placements={} vertex_and_index_bytes={} replaced_faces={}\n", source_faces,
                             selected_faces, world.sections.size(), source_bytes, replacement->indices.size() / 3)
              << std::flush;
    std::array<std::vector<float>, 2> reference;
    for (bool indexed : {false, true}) {
        graphics::Device device(test::validation());
        if (full) {
            // The expanded A/B control needs two complete generations, plus
            // build scratch and targets. Separate device admission still applies.
            auto const budget = device.video_memory_budget();
            if (!budget || budget->budget_bytes <= budget->usage_bytes ||
                (budget->budget_bytes - budget->usage_bytes) < selected_faces * 640ULL + (512ULL << 20))
                GTEST_SKIP() << "Insufficient adapter headroom for a full paired stress run.";
        }
        FrameOptions maps{.technique = Technique::Hard, .ambient_occlusion = false};
        maps.mesh_cluster_culling = maps.gpu_frustum_culling = true;
        maps.ray_build.share_indexed_triangles = indexed;
        auto rays = maps;
        rays.technique = Technique::RayTraced;
        auto const frames = std::array{maps, rays};
        Renderer   view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, maps.ray_geometry_mode, maps.ray_build);
        view.resize(640, 360);
        auto const start = std::chrono::steady_clock::now();
        auto const stats = view.set_capture_world(world, frames);
        auto const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::cout << std::format("share={} publication_ms={:.2f} ray_payload={} order={} directory={} cpu_upload={} nodes={}\n", indexed,
                                 ms, stats.ray_atlas_triangle_bytes, stats.ray_blas_triangle_order_bytes,
                                 stats.ray_atlas_triangle_directory_bytes, stats.ray_atlas_update.cpu_triangle_upload_bytes,
                                 stats.ray_atlas_node_bytes)
                  << std::flush;
        ASSERT_GT(stats.ray_atlas_meshes, 0U);
        EXPECT_EQ(stats.ray_atlas_update.indexed_triangles > 0, indexed);
        if (indexed) {
            auto const faces = stats.ray_atlas_update.indexed_triangles;
            auto const directory = 4 * faces + 28 * stats.ray_atlas_meshes;
            // The exact per-vertex count depends on compacted indexed streams.
            ASSERT_GT(stats.ray_atlas_triangle_bytes, directory);
            EXPECT_EQ((stats.ray_atlas_triangle_bytes - directory) % 8, 0U);
            EXPECT_LT(stats.ray_atlas_triangle_bytes, faces * 196);
        }
        for (unsigned i = 0; i < 2; ++i) {
            view.draw(eye, frames[i]);
            ASSERT_TRUE(view.frame_plan().available());
            ASSERT_EQ(view.frame_plan().effective.technique, frames[i].technique);
            auto const ids = view.capture_surface_ids().pixels;
            ASSERT_GT(std::ranges::count_if(ids, [](auto id) { return id != 0; }), 0);
            auto pixels = view.capture_linear().pixels;
            if (!indexed) {
                reference[i] = std::move(pixels);
                continue;
            }
            ASSERT_EQ(pixels.size(), reference[i].size());
            float peak = 0;
            for (std::size_t j = 0; j < pixels.size(); ++j) {
                auto d = std::abs(pixels[j] - reference[i][j]);
                ASSERT_TRUE(std::isfinite(d));
                peak = std::max(peak, d);
            }
            std::cout << std::format("pass={} peak_delta={}\n", i, peak);
            EXPECT_LE(peak, .0001F);
        }
        device.wait_idle();
        auto const                  before = device.gpu_memory_snapshot();
        graphics::GpuMemorySnapshot overlap;
        test::run_with_gpu_held(device, [&] {
            device.begin();
            view.record(eye, rays);
            device.submit(false);
            auto const fence = device.last_submission();
            auto const update = view.set_capture_world(edited, frames);
            overlap = device.gpu_memory_snapshot();
            EXPECT_FALSE(device.submission_complete(fence));
            EXPECT_TRUE(update.ray_blas_uploaded);
        });
        device.wait_idle();
        view.draw(eye, rays);
        device.wait_idle();
        auto const after = device.gpu_memory_snapshot();
        std::cout << std::format("share={} geometry={} rays={} backing={} held={} retiring_rays={} after={} peak={}\n", indexed,
                                 before.subsystem(Group::Geometry).allocated_bytes, before.subsystem(Group::RayTracing).allocated_bytes,
                                 before.backing_bytes, overlap.backing_bytes, overlap.subsystem(Group::RayTracing).pending_retirement_bytes,
                                 after.backing_bytes, after.residency.peak_backing_bytes)
                  << std::flush;
        EXPECT_GT(overlap.subsystem(Group::RayTracing).pending_retirement_bytes, 0U);
        EXPECT_GE(after.residency.peak_backing_bytes, overlap.backing_bytes);
    }
}

// One continuous deterministic sweep per variant. Copy completed timestamps
// in small batches without draining the queue between them. Quality captures
// run separately, so their synchronous readbacks cannot improve these tails.
TEST(RendererGeometryScaleGpu, DISABLED_LabDetailRoute) {
    wchar_t*    raw = nullptr;
    std::size_t length = 0;
    ASSERT_EQ(_wdupenv_s(&raw, &length, L"TAJS_DEMAND_SCENE"), 0);
    std::unique_ptr<wchar_t, decltype(&std::free)> path(raw, std::free);
    ASSERT_TRUE(path);
    auto const opened = scene::open_scene(path.get());
    auto       world = scene::extract_render_world(opened.document, opened.assets);
    ASSERT_FALSE(world.sections.empty());
    auto const lo = world.bounds.min, hi = world.bounds.max;
    auto const extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    ASSERT_GT(extent, 0.F);
    auto pose = [&](int i) {
        scene::Camera eye{};
        eye.vertical_fov_degrees = 60;
        eye.position = {(lo.x + hi.x) * .5F + std::sin(i / 30.F), (lo.y + hi.y) * .5F, lo.z - extent};
        eye.yaw = -.5F * std::sin(i / 30.F);
        eye.far_distance_m = extent * 5;
        eye.near_distance_m = extent * .001F;
        return eye;
    };
    world.camera = pose(0);
    graphics::Device device(test::validation());
    for (unsigned pair = 0; pair < 5; ++pair) {
        for (unsigned side = 0; side < 2; ++side) {
            bool const paged = (pair + side) % 2;
            Renderer   view(device, test::shader_assets());
            view.resize(1920, 1080);
            FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
            frame.gpu_frustum_culling = true;
            frame.gpu_geometry = frame.mesh_cluster_culling = paged;
            frame.mesh_page_budget_kib = paged ? 256U : 0U;
            frame.static_mesh_lod_error_pixels = paged ? .05F : 0.F;
            frame.recover_mesh_detail = false;
            frame.material_mip_upload_kib = 4096;
            view.set_interactive_world(world, frame);
            for (unsigned i = 0; i < 512; ++i) {
                view.draw(pose(0), frame);
                if (i > 24 && !view.mesh_lods().paging.pending_sources && !view.material_mips().pending)
                    break;
            }
            ASSERT_EQ(view.mesh_lods().paging.pending_sources, 0U);
            ASSERT_EQ(view.mesh_lods().paging.watched_pages > 0, paged);
            device.wait_idle();
            view.collect_diagnostics();
            auto                id = view.last_recorded_frame_id();
            auto const          initial = view.page_demand();
            std::vector<double> draws, gpu;
            // Frame IDs share a namespace with markers and submissions.
            std::vector<std::uint64_t> submitted;
            submitted.reserve(1000);
            unsigned unmet = 0, uploads = 0, refreshes = 0;
            auto     collect = [&] {
                view.collect_diagnostics();
                for (auto const& f : view.diagnostics_history(id)) {
                    ASSERT_EQ(f->frame_id, submitted.at(gpu.size()));
                    id = f->frame_id;
                    ASSERT_EQ(f->plan.effective.gpu_geometry, paged);
                    ASSERT_EQ(f->gpu.status, diagnostics::Status::Valid);
                    ASSERT_GT(f->gpu.frequency, 0U);
                    ASSERT_GT(f->gpu.ticks.size(), 1U);
                    gpu.push_back(1000. * (f->gpu.ticks.back() - f->gpu.ticks.front()) / f->gpu.frequency);
                    auto const& pages = f->workload.detail_pages;
                    unmet += pages.unmet_pages != 0;
                    uploads += pages.uploads;
                    refreshes += pages.feedback_refresh;
                }
            };
            for (int i = 1; i <= 1000; ++i) {
                auto eye = pose(i);
                auto start = std::chrono::steady_clock::now();
                view.draw(eye, frame, FrameExecution::Queued);
                draws.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
                submitted.push_back(view.last_recorded_frame_id());
                if (i % 100 == 0)
                    ASSERT_NO_FATAL_FAILURE(collect());
            }
            device.wait_idle();
            ASSERT_NO_FATAL_FAILURE(collect());
            ASSERT_EQ(gpu.size(), 1000U);
            auto const end = view.page_demand();
            std::ranges::sort(draws);
            std::ranges::sort(gpu);
            std::cout
                << std::format(
                       "pair={} paged={} draw_ms_p50_p95_p99_max={:.3f},{:.3f},{:.3f},{:.3f} gpu_ms_p50_p95_p99_max={:.3f},{:.3f},{:.3f},{:.3f} refreshes={} uploads={} unmet_frames={} cpu_votes={} gpu_votes={} invalid={} expired={}\n",
                       pair, paged, draws[499], draws[949], draws[989], draws.back(), gpu[499], gpu[949], gpu[989], gpu.back(), refreshes,
                       uploads, unmet, end.cpu_requests - initial.cpu_requests, end.gpu_requests - initial.gpu_requests,
                       end.invalid - initial.invalid, end.expired - initial.expired)
                << std::flush;
            if (paged) {
                EXPECT_GT(end.gpu_requests, initial.gpu_requests);
                EXPECT_EQ(end.cpu_requests, initial.cpu_requests);
                EXPECT_EQ(end.invalid, initial.invalid);
            }
        }
    }
}

// Resource accounting excludes descriptor heaps. Compare the old and new
// frame heap capacities separately. DXGI observations include driver activity.
void measure_descriptor_capacity(graphics::Device& device, bool indexed) {
    constexpr auto base = frame_layout::material_texture_srv + MaterialTextures::slot_count + frame_layout::geometry_descriptor_count;
    auto const     slots = base + (indexed ? frame_layout::ray_geometry_descriptor_count : 0U);
    constexpr auto type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    auto const     before = device.video_memory_budget();
    // Hold a batch together to reduce noise from reusing one driver's heap.
    std::array<graphics::DescriptorHeap, 8> heaps;
    for (auto& heap : heaps)
        heap = graphics::DescriptorHeap(device.native(), type, slots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, nullptr,
                                        graphics::CommandQueue::slot_count, device.capabilities().gpu_descriptor_copy);
    auto const after = device.video_memory_budget();
    if (before && after)
        std::cout << std::format("heap slots={} increment={} versions={} eight_heaps_local_delta={}\n", slots,
                                 device.native().GetDescriptorHandleIncrementSize(type), graphics::CommandQueue::slot_count,
                                 static_cast<std::int64_t>(after->usage_bytes) - static_cast<std::int64_t>(before->usage_bytes));
}

void print_times(unsigned pair, bool indexed, char const* stage, std::vector<double>& times) {
    std::cout << std::format("timing pair={} indexed={} stage={} ms=", pair, indexed, stage);
    for (double t : times)
        std::cout << t << ',';
    std::ranges::sort(times);
    auto const n = times.size();
    std::cout << std::format(" median={} p95={} max={}\n", times.at((n - 1) / 2), times.at((95 * n - 1) / 100), times.back()) << std::flush;
}

// Static-camera experiment. Combine raw visibility before applying artistic
// intensity. A saturated mask would lose blocker counts between phases.
void measure_ray_ao(graphics::Device& device, scene::RenderWorldSnapshot& world, FrameOptions frame, unsigned width, unsigned height) {
    auto options = graphics::graphics_diagnostics_options();
    frame.ao_intensity = 1.F;
    frame.output = Output::Occlusion;
    world.camera.vertical_fov_degrees = 20;
    constexpr unsigned a = 0x421, b = 0x812, c = 0x284, d = 0x148;
    static_assert((a | b | c | d) == 0xfff);
    std::vector<float>                           full;
    std::vector<scene::EntityId>                 ids;
    unsigned                                     queries = 0;
    std::array<std::uint32_t, ray_counter_count> baseline{};
    for (std::string_view arm : {"native", "median", "morton", "expanded", "opaque"}) {
        SCOPED_TRACE(arm);
        frame.ray_build.instance_build = arm == "median"   ? scene::RayBuildMethod::Median
                                         : arm == "morton" ? scene::RayBuildMethod::Morton
                                                           : scene::RayBuildMethod::BinnedSah;
        frame.ray_build.share_indexed_triangles = arm != "expanded";
        if (arm == "opaque") {
            unsigned changed = 0;
            for (auto& row : world.sections)
                if (row.material.alpha_blend || row.material.alpha_cutoff > 0) {
                    row.material.alpha_blend = false;
                    row.material.alpha_cutoff = 0;
                    ++changed;
                }
            std::cout << "coverage_sections=" << changed << std::endl;
            if (!changed)
                continue;
        }
        frame.ray_ao_sample_mask = 0xfffU;
        options.ray_counters = false;
        graphics::configure_graphics_diagnostics(options);
        Renderer view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
        view.resize(width, height);
        auto const start = std::chrono::steady_clock::now();
        auto const info = view.set_capture_world(world, {&frame, 1});
        auto const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::cout << std::format("{} publish_ms={} indexed={} bytes={}\n", arm, ms, info.ray_atlas_update.indexed_triangles,
                                 info.ray_atlas_triangle_bytes);
        EXPECT_EQ(info.ray_atlas_update.indexed_triangles > 0, frame.ray_build.share_indexed_triangles);
        std::vector<float> sum(width * height);
        std::uint64_t      blockers = 0, cycle = 0;
        for (auto mask : {0xfffU, a | b, c | d, a, b, c, d}) {
            SCOPED_TRACE(mask);
            frame.ray_ao_sample_mask = mask;
            options.ray_counters = false;
            graphics::configure_graphics_diagnostics(options);
            std::vector<double> times;
            for (unsigned i = 0; i < 15; ++i) {
                view.reset_surface_history();
                view.draw(world.camera, frame);
                auto const done = view.latest_completed_frame();
                ASSERT_TRUE(done && done->frame_id == view.last_recorded_frame_id());
                ASSERT_EQ(done->stage_shader(Stage::Occlusion), "RayAmbientOcclusion-compressed8.dxil");
                if (i >= 3)
                    times.push_back(test::frame_cost(*done).pass_ms[static_cast<unsigned>(Stage::Occlusion)]);
            }
            std::ranges::sort(times);
            auto const image = view.capture_linear(frame.output);
            auto const surfaces = view.capture_surface_ids().pixels;
            ASSERT_EQ(surfaces.size(), sum.size());
            ASSERT_EQ(image.pixels.size(), sum.size() * 4);
            options.ray_counters = true;
            graphics::configure_graphics_diagnostics(options);
            view.reset_surface_history();
            view.draw(world.camera, frame);
            auto const done = view.latest_completed_frame();
            ASSERT_TRUE(done && done->frame_id == view.last_recorded_frame_id());
            ASSERT_EQ(done->plan.ray_counter_stage(), Stage::Occlusion);
            ASSERT_TRUE(done->ray_counters.status == diagnostics::Status::Valid && !done->ray_counters.overflow);
            EXPECT_TRUE(view.capture_linear(frame.output).pixels == image.pixels);
            auto const& v = done->ray_counters.values;
            auto const  rays = static_cast<unsigned>(std::popcount(mask));
            ASSERT_GT(v[1], 0U);
            std::cout
                << std::format(
                       "{} mask={:03x} rays={} median_ms={:.5f} p95={:.5f} queries={} TLAS={} BLAS={} triangles={} alpha={} blocks={} stack={}/{}\n",
                       arm, mask, rays, (times[5] + times[6]) / 2, times.back(), v[1], v[5], v[6], v[3], v[4], v[22], v[13], v[14])
                << std::flush;
            if (full.empty()) {
                baseline = v;
                full = image.pixels;
                ids = surfaces;
                queries = v[1];
                blockers = v[22];
                ASSERT_GT(blockers, 0U);
                continue;
            }
            if (arm == "opaque") {
                EXPECT_EQ(v[4], 0U);
                std::cout << "changed_ao_channels="
                          << std::inner_product(full.begin(), full.end(), image.pixels.begin(), 0U, std::plus<>(), std::not_equal_to<>())
                          << " changed_primary_pixels="
                          << std::inner_product(ids.begin(), ids.end(), surfaces.begin(), 0U, std::plus<>(), std::not_equal_to<>())
                          << std::endl;
                break;
            }
            ASSERT_TRUE(ids == surfaces);
            EXPECT_EQ(v[1] * 12U, queries * rays);
            if (arm != "native") {
                EXPECT_TRUE(full == image.pixels);
                EXPECT_EQ(v[22], baseline[22]);
                if (arm == "expanded")
                    EXPECT_EQ(v, baseline);
                break;
            }
            cycle += v[22];
            double   squared = 0, filtered = 0;
            unsigned covered = 0;
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x) {
                    auto const i = y * width + x;
                    auto const sample = image.pixels[i * 4];
                    sum[i] += sample;
                    if (!ids[i])
                        continue;
                    ++covered;
                    auto const error = sample - full[i * 4];
                    squared += error * error;
                    // Entity-gated 3x3 binomial kernel. CPU quality probe only.
                    float weight = 0, total = 0;
                    for (unsigned j = y ? y - 1 : y; j <= std::min(y + 1, height - 1); ++j)
                        for (unsigned k = x ? x - 1 : x; k <= std::min(x + 1, width - 1); ++k) {
                            auto const index = j * width + k;
                            if (ids[index] != ids[i])
                                continue;
                            float const w = (j == y ? 2.F : 1.F) * (k == x ? 2.F : 1.F);
                            weight += w;
                            total += w * image.pixels[index * 4];
                        }
                    auto const delta = total / weight - full[i * 4];
                    filtered += delta * delta;
                }
            ASSERT_GT(covered, 0U);
            std::cout << std::format("covered={} rmse={} spatial_rmse={}\n", covered, std::sqrt(squared / covered),
                                     std::sqrt(filtered / covered));
            if (mask == (c | d) || mask == d) {
                EXPECT_EQ(cycle, blockers);
                float worst = 0;
                for (std::size_t i = 0; i < sum.size(); ++i)
                    worst = std::max(worst, std::abs(sum[i] * static_cast<float>(rays) / 12.F - full[i * 4]));
                EXPECT_LE(worst, 1.F / 255.F + .000001F);
                std::cout << "cycle_max_error=" << worst << std::endl;
                std::ranges::fill(sum, 0.F);
                cycle = 0;
            }
        }
    }
}

// Scheduling may change phase latency and count, never coverage or the final estimate.
void measure_path_schedule(graphics::Device& device, Renderer& view, scene::Camera const& eye, FrameOptions frame) {
    constexpr unsigned width = 1920U, height = 1080U;
    view.resize(width, height);
    std::cout << std::format("primary={} mesh_proposals={}\n", frame.software_primary() ? "software" : "raster", frame.mesh_light_sampling);
    frame.reference_samples = 3;
    frame.reference_samples_per_frame = 1;
    std::vector<float> control;
    for (unsigned arm = 0; arm < 3; ++arm) {
        frame.path_progressive_preview = arm != 1;
        frame.path_phase_target_ms = arm == 2 ? 5.F : 0.F;
        view.reset_surface_history();
        for (unsigned sample = 0; sample < frame.reference_samples; ++sample) {
            unsigned      submissions = 0;
            std::uint64_t pixels = 0;
            double        trace = 0, resolve = 0, peak = 0, scene_ms = 0;
            do {
                view.draw(eye, frame, FrameExecution::WaitSingle);
                auto const done = view.latest_completed_frame();
                ASSERT_TRUE(done);
                ASSERT_TRUE(done->timings.measured(Stage::Reference));
                ASSERT_EQ(!done->path_kernels.empty(), frame.path_wavefront);
                ASSERT_EQ(done->path_phase, submissions);
                ++submissions;
                ASSERT_LE(submissions, done->path_phase_count);
                pixels += done->workload.pixel_samples;
                double const ms = done->timings.stage(Stage::Reference);
                double const extra = done->timings.stage(Stage::PathResolve);
                scene_ms += test::frame_cost(*done).total_ms;
                trace += ms;
                resolve += extra;
                peak = std::max(peak, ms + extra);
                if (done->path_phase == 0U)
                    std::cout << std::format("preview={} target={} sample={} slots={} shader={} ", frame.path_progressive_preview,
                                             frame.path_phase_target_ms, sample + 1U, done->path_bounce_budget,
                                             done->stage_shader(Stage::Reference));
            } while (view.path_phase());
            ASSERT_EQ(pixels, width * height);
            ASSERT_EQ(view.path_samples(), sample + 1U);
            std::cout << std::format("submissions={} integration_ms={:.3f} resolve_ms={:.3f} peak_ms={:.3f} scene_ms={:.3f}", submissions,
                                     trace, resolve, peak, scene_ms)
                      << std::endl;
        }
        auto const image = view.capture_linear(frame.output);
        if (!arm)
            control = image.pixels;
        else
            EXPECT_TRUE(image.pixels == control);
    }
    // Compare complete batches through the display entry point. Drain only
    // the final list, excluding readback, window composition and presentation.
    frame.path_complete_updates = true;
    for (float target : {0.F, 5.F}) {
        frame.path_phase_target_ms = target;
        view.reset_surface_history();
        for (unsigned sample = 0; sample < frame.reference_samples; ++sample) {
            unsigned   submissions = 1;
            auto const start = std::chrono::steady_clock::now();
            static_cast<void>(device.begin());
            view.record_for_display(eye, frame, [&] {
                device.submit(false);
                ++submissions;
                static_cast<void>(device.begin());
            });
            device.submit();
            auto const elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            ASSERT_EQ(view.path_phase(), 0U);
            ASSERT_EQ(view.path_samples(), sample + 1U);
            view.collect_diagnostics();
            auto const done = view.latest_completed_frame();
            ASSERT_TRUE(done);
            ASSERT_EQ(done->path_phase_count, submissions);
            ASSERT_EQ(done->path_phase + 1U, submissions);
            EXPECT_FALSE(done->plan.executes(Stage::PathResolve));
            ASSERT_EQ(!done->path_kernels.empty(), frame.path_wavefront);
            ASSERT_TRUE(done->scene_gpu_ms());
            ASSERT_TRUE(done->submission_gpu_ms());
            if (submissions > 1)
                EXPECT_GT(*done->scene_gpu_ms(), *done->submission_gpu_ms());
            std::cout << std::format("complete target={} sample={} submissions={} wall_ms={:.3f} scene_ms={:.3f} last_ms={:.3f}", target,
                                     sample + 1U, submissions, elapsed, *done->scene_gpu_ms(), *done->submission_gpu_ms())
                      << std::endl;
        }
        EXPECT_TRUE(view.capture_linear(frame.output).pixels == control);
    }
}

enum class LabStudy { Passes, RayAO, Paths, Schedule };

// Keep the camera, publication and native materials fixed. Timing includes
// neither diagnostic atomics nor capture. The counter draw replays sample zero.
void lab_pass_costs(LabStudy study, bool wavefront = true) {
    wchar_t*    raw = nullptr;
    std::size_t length = 0;
    ASSERT_EQ(_wdupenv_s(&raw, &length, L"TAJS_DEMAND_SCENE"), 0);
    std::unique_ptr<wchar_t, decltype(&std::free)> path(raw, std::free);
    ASSERT_TRUE(path);
    auto const opened = scene::open_scene(path.get());
    auto       world = scene::extract_render_world(opened.document, opened.assets);
    ASSERT_FALSE(world.sections.empty());
    auto const lo = world.bounds.min, hi = world.bounds.max;
    auto const extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    ASSERT_GT(extent, 0.F);
    auto& eye = world.camera;
    eye = {};
    eye.vertical_fov_degrees = 60;
    eye.position = {(lo.x + hi.x) * .5F, (lo.y + hi.y) * .5F, lo.z - extent};
    eye.near_distance_m = extent * .001F;
    eye.far_distance_m = extent * 5;
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    auto options = restore.saved;
    options.gpu_timestamps = true;
    options.detailed_gpu = false;
    options.ray_counters = false;
    graphics::configure_graphics_diagnostics(options);
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency())
        GTEST_SKIP() << "Requires GPU timestamps";
    constexpr unsigned width = 320, height = 180;
    FrameOptions       screen{.technique = Technique::Hard, .ambient_occlusion = true};
    screen.ao_radius = .25F;
    screen.path_wavefront = wavefront;
    screen.reference_samples = 1;
    screen.reference_bounces = 4;
    auto ao = screen;
    ao.ray_ambient_occlusion = true;
    if (study == LabStudy::RayAO)
        return measure_ray_ao(device, world, ao, width, height);
    auto wide = ao;
    wide.ao_radius = 1.15F;
    auto transport = screen;
    transport.path_transport = true;
    transport.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    auto reference = transport;
    select_frame_output(reference, Output::PathReference);
    bool const paths = study == LabStudy::Paths || study == LabStudy::Schedule;
    auto       raster = transport;
    raster.primary_visibility = scene::PrimaryVisibility::Raster;
    // Keep sample zero and the seed fixed. A depth-one path still evaluates
    // surface lighting and shadow connections. Raster primary changes jitter.
    auto depth = [](FrameOptions frame, unsigned limit) {
        frame.reference_bounces = limit;
        return frame;
    };
    auto phased = depth(transport, 2);
    phased.reference_samples_per_frame = .25F;
    auto next = transport;
    next.reference_samples = 2;
    auto deep = depth(transport, 7);
    auto deep_mesh = deep;
    deep_mesh.mesh_light_sampling = true;
    auto     frames = paths ? std::vector{depth(transport, 1),
                                          depth(transport, 2),
                                          phased,
                                          transport,
                                          next,
                                          depth(raster, 1),
                                          depth(raster, 2),
                                          raster,
                                          reference,
                                          deep,
                                          deep_mesh}
                            : std::vector{screen, ao, wide, transport, reference};
    auto     labels = paths ? std::vector{"software1", "software2", "software2-phased", "software4", "software4-next", "raster1",
                                          "raster2",   "raster4",   "reference4",       "software7", "software7-mesh"}
                            : std::vector{"screen", "ray025", "ray115", "transport", "reference"};
    Renderer view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, ao.ray_geometry_mode, ao.ray_build);
    view.resize(width, height);
    auto const info = view.set_capture_world(world, frames);
    std::cout << std::format("meshes={} leaves={} fallback={} lights={} extent={}\n", info.ray_atlas_meshes, info.ray_atlas_single_leaves,
                             info.ray_atlas_binary_fallbacks, world.lights.size(), extent)
              << std::flush;
    for (float fov : {60.F, 20.F}) {
        eye.vertical_fov_degrees = fov;
        SCOPED_TRACE(fov);
        std::cout << "vertical_fov=" << fov << std::endl;
        if (study == LabStudy::Schedule) {
            for (bool proposals : {false, true}) {
                auto scheduled = transport;
                scheduled.mesh_light_sampling = proposals;
                measure_path_schedule(device, view, eye, scheduled);
            }
            auto lab_raster = raster;
            lab_raster.mesh_light_sampling = true;
            measure_path_schedule(device, view, eye, lab_raster);
            continue;
        }
        std::vector<float>                           unphased;
        std::array<std::uint64_t, ray_counter_count> unphased_counts{};
        for (unsigned m = 0; m < frames.size(); ++m) {
            SCOPED_TRACE(labels[m]);
            auto const& frame = frames[m];
            auto const  stage = !paths && m < 3 ? Stage::Occlusion : Stage::Reference;
            auto const  draw = [&](FrameOptions const& request) {
                view.reset_surface_history();
                auto const begin = paths ? request.reference_samples - 1U : 0U;
                if (begin) {
                    view.draw(eye, request);
                    test::require(view.path_samples() == begin, "Expected one completed batch before timing refinement");
                }
                auto const before = view.last_recorded_frame_id();
                // Wait would ignore the fractional interactive rate. Submit
                // one phase at a time for both sides of the scheduling control.
                if (paths) {
                    unsigned submissions = 0;
                    do {
                        test::require(++submissions <= 4, "Unexpected path phase count");
                        view.draw(eye, request, FrameExecution::WaitSingle);
                    } while (view.path_phase() != 0U);
                } else {
                    view.draw(eye, request);
                }
                auto phases = view.diagnostics_history(before);
                test::require(!phases.empty() && phases.back()->frame_id == view.last_recorded_frame_id(), "Missing measured frame");
                for (auto const& done : phases)
                    test::require(!done->stage_shader(stage).empty(), "Missing measured pass");
                if (stage == Stage::Reference)
                    test::require_path_batch(phases, begin, 1);
                return phases;
            };
            std::array<std::vector<double>, stages.size()> intervals;
            std::vector<double>                            pass, total;
            for (unsigned i = 0; i < 15; ++i) {
                auto const  phases = draw(frame);
                auto const& first = *phases.front();
                if (paths)
                    ASSERT_EQ(!first.path_kernels.empty(), wavefront);
                if (i == 0)
                    std::cout << labels[m] << " shader=" << first.stage_shader(stage) << " lighting=" << first.stage_shader(Stage::Lighting)
                              << " phases=" << phases.size() << std::endl;
                if (i < 3)
                    continue;
                test::FrameCost cost;
                for (auto const& done : phases) {
                    auto const phase = test::frame_cost(*done);
                    cost.total_ms += phase.total_ms;
                    for (unsigned j = 0; j < intervals.size(); ++j)
                        if (done->plan.executes(static_cast<Stage>(j)))
                            cost.pass_ms[j] += phase.pass_ms[j];
                }
                pass.push_back(cost.pass_ms[static_cast<unsigned>(stage)]);
                total.push_back(cost.total_ms);
                for (unsigned j = 0; j < intervals.size(); ++j)
                    if (first.plan.executes(static_cast<Stage>(j)))
                        intervals[j].push_back(cost.pass_ms[j]);
            }
            std::cout << "median_ms";
            for (unsigned index = 0; index < intervals.size(); ++index) {
                auto& series = intervals[index];
                if (series.empty())
                    continue;
                std::ranges::sort(series);
                auto const n = series.size();
                std::cout << " " << stages[index].key << "=" << (series[(n - 1) / 2] + series[n / 2]) * .5;
            }
            std::cout << std::endl;
            std::ranges::sort(pass);
            std::ranges::sort(total);
            std::cout << std::format("{} pass_ms={} p95={} scene_ms={}\n", labels[m], (pass[5] + pass[6]) * .5, pass.back(),
                                     (total[5] + total[6]) * .5)
                      << std::flush;
            if (!paths && !m)
                continue;
            // Scalar readback requires an explicit AO output. Isolate that pass
            // for both replays so lighting cannot hide a change to the mask.
            auto replay = frame;
            if (stage == Stage::Occlusion) {
                replay.output = Output::Occlusion;
                auto const isolated = draw(replay);
                ASSERT_EQ(isolated.front()->stage_shader(stage), "RayAmbientOcclusion-compressed8.dxil");
            }
            auto const                   control = view.capture_linear(replay.output);
            std::array<std::uint64_t, 4> queue_work{};
            if (paths) {
                // A separate replay keeps extra timestamp queries out of the medians.
                options.detailed_gpu = true;
                graphics::configure_graphics_diagnostics(options);
                auto const                    details = draw(frame);
                std::map<std::string, double> kernel_ms;
                double                        integration = 0, accumulation = 0;
                for (auto const& done : details) {
                    ASSERT_TRUE(done->detailed_gpu && !done->details_truncated);
                    auto const& rows = done->path_bounces;
                    ASSERT_EQ(rows.size(), wavefront ? frame.reference_bounces : 0U);
                    if (wavefront) {
                        ASSERT_EQ(rows.front().active, done->workload.pixel_samples);
                        queue_work[0] += rows.front().active;
                        for (unsigned i = 0; i < rows.size(); ++i) {
                            auto const& b = rows[i];
                            EXPECT_LE(b.packets, b.active);
                            EXPECT_LE(b.active, b.packets * path_packet_size);
                            EXPECT_GE(b.active, b.misses + b.unlit);
                            if (i + 1U < rows.size()) {
                                EXPECT_EQ(b.active, b.misses + b.unlit + b.rejected + b.invalid_throughput + b.roulette + b.continued);
                                EXPECT_EQ(rows[i + 1].active, b.continued);
                                EXPECT_LE(rows[i + 1].packets, b.packets);
                            } else {
                                EXPECT_EQ(b.rejected + b.invalid_throughput + b.roulette + b.continued, 0U);
                            }
                            queue_work[1] += b.active;
                            queue_work[2] += b.continued;
                            queue_work[3] += b.roulette;
                            std::cout << std::format(
                                "bounce={} active={} slots={} misses={} unlit={} rejected={} invalid={} roulette={} continued={}\n", i + 1,
                                b.active, b.packets * path_packet_size, b.misses, b.unlit, b.rejected, b.invalid_throughput, b.roulette,
                                b.continued);
                        }
                    }
                    unsigned traced = 0, resolved = 0, mesh_dispatches = 0;
                    for (auto const& detail : done->gpu_details) {
                        if (detail.stage != Stage::Reference && detail.stage != Stage::PathResolve)
                            continue;
                        ASSERT_TRUE(detail.valid);
                        if (detail.stage == Stage::Reference) {
                            integration += detail.milliseconds;
                            kernel_ms[detail.label] += detail.milliseconds;
                            if (detail.label == "Path mesh light")
                                ++mesh_dispatches;
                            if (detail.label == "Path integration dispatch" || detail.label == "Path generation")
                                ++traced;
                        } else if (detail.stage == Stage::PathResolve && detail.label == "Phase accumulation draw") {
                            accumulation += detail.milliseconds;
                            ++resolved;
                        }
                    }
                    EXPECT_EQ(traced, 1U);
                    // The Bistro mesh study records one proposal dispatch per
                    // nonfinal bounce, even when the indirect group count is zero.
                    EXPECT_EQ(mesh_dispatches, wavefront && frame.mesh_light_sampling ? frame.reference_bounces - 1U : 0U);
                    EXPECT_EQ(resolved, done->plan.executes(Stage::PathResolve) ? 1U : 0U);
                }
                std::cout << std::format("detail_replay integration_ms={} accumulation_ms={}\n", integration, accumulation);
                for (auto const& [label, ms] : kernel_ms)
                    std::cout << std::format("kernel={} ms={:.4f}\n", label, ms);
                EXPECT_TRUE(view.capture_linear(replay.output).pixels == control.pixels);
                options.detailed_gpu = false;
            }
            options.ray_counters = true;
            graphics::configure_graphics_diagnostics(options);
            auto const                                   counted = draw(replay);
            std::array<std::uint64_t, ray_counter_count> counts{};
            for (auto const& done : counted) {
                ASSERT_EQ(done->plan.ray_counter_stage(), stage);
                ASSERT_EQ(done->ray_counters.status, diagnostics::Status::Valid);
                ASSERT_FALSE(done->ray_counters.overflow);
                for (unsigned j = 0; j < counts.size(); ++j) {
                    std::uint64_t const value = done->ray_counters.values[j];
                    if (j == 13 || j == 14)
                        counts[j] = std::max(counts[j], value);
                    else
                        counts[j] += value;
                }
            }
            std::cout << "instrumented=" << counted.front()->stage_shader(stage);
            for (unsigned j = 0; j < counts.size(); ++j)
                std::cout << " " << ray_counter_names[j] << "=" << counts[j];
            std::cout << std::endl;
            if (stage == Stage::Occlusion) {
                ASSERT_GT(counts[1], 0U);
                EXPECT_EQ(counts[1] % 12, 0U);
                EXPECT_EQ(counts[0], 0U);
            }
            if (paths) {
                auto const& plan = counted.front()->plan;
                ASSERT_EQ(plan.path_uses_surface(), !frame.software_primary());
                ASSERT_EQ(plan.effective.reference_bounces, frame.reference_bounces);
                ASSERT_EQ(counts[8], width * height);
                ASSERT_EQ(plan.effective.mesh_light_sampling, frame.mesh_light_sampling);
                // Each surface continuation adds one step. Roulette can stop
                // a path only once, including in the seven-bounce study.
                EXPECT_EQ(counts[9], counts[8] + counts[10]);
                EXPECT_LE(counts[12], counts[8]);
                if (wavefront) {
                    EXPECT_EQ(queue_work[0], counts[8]);
                    EXPECT_EQ(queue_work[1], counts[9]);
                    EXPECT_EQ(queue_work[2], counts[10]);
                    EXPECT_EQ(queue_work[3], counts[12]);
                }
                if (frame.software_primary() && frame.reference_bounces == 2) {
                    if (frame.reference_samples_per_frame == 1.F) {
                        ASSERT_EQ(counted.size(), 1U);
                        unphased = control.pixels;
                        unphased_counts = counts;
                    } else {
                        ASSERT_EQ(counted.size(), 4U);
                        EXPECT_EQ(counts, unphased_counts);
                        EXPECT_TRUE(control.pixels == unphased);
                    }
                }
                ASSERT_GE(counts[9], counts[8]);
                if (frame.reference_bounces == 1) {
                    EXPECT_EQ(counts[10], 0U);
                    EXPECT_EQ(counts[0], frame.software_primary() ? counts[8] : 0U);
                }
                auto const queries = static_cast<double>(counts[0] + counts[1]);
                if (queries > 0)
                    std::cout << std::format("per_query tlas={:.3f} blas={:.3f} triangles={:.3f}\n",
                                             static_cast<double>(counts[5]) / queries, static_cast<double>(counts[6]) / queries,
                                             static_cast<double>(counts[3]) / queries);
            }
            auto const measured = view.capture_linear(replay.output);
            ASSERT_EQ(control.pixels.size(), width * height * 4U);
            ASSERT_EQ(measured.pixels.size(), control.pixels.size());
            float delta = 0;
            for (std::size_t j = 0; j < control.pixels.size(); ++j) {
                auto const diff = std::abs(control.pixels[j] - measured.pixels[j]);
                ASSERT_TRUE(std::isfinite(diff));
                delta = std::max(delta, diff);
            }
            std::cout << "max_delta=" << delta << std::endl;
            EXPECT_LE(delta, stage == Stage::Occlusion ? 0.F : .0002F);
            options.ray_counters = false;
            graphics::configure_graphics_diagnostics(options);
        }
        if (paths && fov == 20.F) {
            // Exercise the long preview grid separately from the timed comparisons.
            // Compare against a complete software sample with the same seed.
            test::TestDirectory evidence;
            auto                preview = depth(transport, 2);
            preview.reference_samples_per_frame = .016F;
            view.reset_surface_history();
            for (unsigned step = 1; step <= 64; ++step) {
                view.draw(eye, preview, FrameExecution::WaitSingle);
                ASSERT_EQ(view.path_phase(), step % 64U);
                if (step == 1 || step == 4 || step == 16 || step == 64)
                    platform::write_png(evidence.path() / std::format("preview-{}.png", step), width, height, view.capture());
            }
            EXPECT_TRUE(view.capture_linear(preview.output).pixels == unphased);
        }
    }
}

TEST(RendererGeometryScaleGpu, DISABLED_LabPassCosts) { lab_pass_costs(LabStudy::Passes); }

TEST(RendererGeometryScaleGpu, DISABLED_LabRayAO) { lab_pass_costs(LabStudy::RayAO); }

TEST(RendererGeometryScaleGpu, DISABLED_LabPathSchedule) { lab_pass_costs(LabStudy::Schedule); }

TEST(RendererGeometryScaleGpu, DISABLED_LabPathCosts) { lab_pass_costs(LabStudy::Paths); }

TEST(RendererGeometryScaleGpu, DISABLED_LabFusedPathSchedule) { lab_pass_costs(LabStudy::Schedule, false); }

TEST(RendererGeometryScaleGpu, DISABLED_LabFusedPathCosts) { lab_pass_costs(LabStudy::Paths, false); }

TEST(RendererGeometryScaleGpu, DISABLED_LabIndexedMaterials) {
    wchar_t*    raw = nullptr;
    std::size_t length = 0;
    ASSERT_EQ(_wdupenv_s(&raw, &length, L"TAJS_DEMAND_SCENE"), 0);
    std::unique_ptr<wchar_t, decltype(&std::free)> path(raw, std::free);
    ASSERT_TRUE(path);
    auto const         opened = scene::open_scene(path.get());
    auto               world = scene::extract_render_world(opened.document, opened.assets);
    constexpr unsigned width = 320, height = 180, samples = 40;
    ASSERT_FALSE(world.sections.empty());
    auto const lo = world.bounds.min, hi = world.bounds.max;
    auto const extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    ASSERT_GT(extent, 0.F);
    auto& eye = world.camera;
    eye = {};
    eye.vertical_fov_degrees = 60;
    eye.position = {(lo.x + hi.x) * .5F, (lo.y + hi.y) * .5F, lo.z - extent};
    eye.far_distance_m = extent * 5;
    eye.near_distance_m = extent * .001F;
    if (world.lights.empty()) {
        world.lights = test::world().lights;
        world.lights.front().properties.direction = {0.F, .6F, -.8F};
        world.lights.front().properties.shadows = true;
    }
    std::unordered_set<scene::EntityId> masks;
    unsigned                            textured = 0, normals = 0;
    for (auto const& row : world.sections) {
        auto const& m = row.material;
        textured += !!m.base_color_texture.image;
        normals += !!m.normal_texture.image;
        if (m.alpha_cutoff > 0 && m.base_color_texture.image)
            masks.insert(row.id);
    }
    ASSERT_GT(textured, 0U);
    std::cout << std::format("scene={} sections={} textured={} normal={} masked={}\n", std::filesystem::path(path.get()).stem().string(),
                             world.sections.size(), textured, normals, masks.size())
              << std::flush;
    struct Restore {
        graphics::GraphicsDiagnosticsOptions prior = graphics::graphics_diagnostics_options();
        ~Restore() { graphics::configure_graphics_diagnostics(prior); }
    } restore;
    auto options = restore.prior;
    options.gpu_timestamps = true;
    options.ray_counters = false;
    graphics::configure_graphics_diagnostics(options);

    // A missing binding must not silently turn a cutout fixture into an opaque comparison.
    auto const name = std::filesystem::path(path.get()).stem();
    if (name == "AlphaBlendModeTest" || name == "CompareAlphaCoverage")
        ASSERT_FALSE(masks.empty());
    for (bool with_ray_slots : {false, true, true, false, false, true}) {
        graphics::Device probe(test::validation());
        measure_descriptor_capacity(probe, with_ray_slots);
    }
    // Every arm starts with a fresh device and a raster-only publication.
    // The control only changes the triangle backing, never the material policy.
    ASSERT_TRUE(scene::RayBuildSettings{}.share_indexed_triangles);
    constexpr std::array names{"raster", "primary", "reflections", "path"};
    constexpr std::array stages_to_time{Stage::Surface, Stage::Surface, Stage::Reflections, Stage::Reference};
    for (unsigned pair = 0; pair < 3; ++pair) {
        std::array<platform::LinearImage, 4>                   images;
        std::array<SurfaceIdImage, 2>                          identities;
        std::array<std::array<unsigned, ray_counter_count>, 2> counts{};
        for (unsigned arm = 0; arm < 2; ++arm) {
            bool const indexed = (pair + arm) % 2;
            SCOPED_TRACE(std::format("pair={} indexed={}", pair, indexed));
            graphics::Device device(test::validation());
            FrameOptions     raster{.technique = Technique::Hard, .ambient_occlusion = false};
            raster.ray_build.share_indexed_triangles = indexed;
            auto primary = raster;
            primary.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
            primary.technique = Technique::RayTraced;
            auto reflection = raster;
            reflection.specular_indirect = scene::SpecularIndirect::RayTraced;
            reflection.indirect_ray_budget = width * height;
            auto path_frame = primary;
            path_frame.path_transport = true;
            path_frame.reference_bounces = 2;
            path_frame.reference_samples = samples + 6;
            path_frame.path_seed = 731U;
            std::array frames{raster, primary, reflection, path_frame};
            Renderer   view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, raster.ray_geometry_mode, raster.ray_build);
            view.resize(width, height);
            auto const before = device.gpu_memory_snapshot().subsystem(Group::RayTracing).allocated_bytes;
            auto const initial = view.set_capture_world(world, {&raster, 1});
            EXPECT_EQ(initial.ray_atlas_meshes, 0U);
            ASSERT_GT(initial.texture_uploads, 0U);
            for (unsigned mode = 0; mode < frames.size(); ++mode) {
                SCOPED_TRACE(names[mode]);
                auto const& f = frames[mode];
                if (mode == 1) {
                    auto const published = view.set_capture_world(world, std::span(frames).subspan(1));
                    ASSERT_GT(published.ray_atlas_meshes, 0U);
                    ASSERT_EQ(published.ray_atlas_update.indexed_triangles > 0, indexed);
                    std::cout << std::format("rays indexed={} meshes={} indexed_faces={} payload={}\n", indexed, published.ray_atlas_meshes,
                                             published.ray_atlas_update.indexed_triangles, published.ray_atlas_triangle_bytes);
                }
                std::vector<double> times, shadows;
                for (unsigned i = 0; i < samples + 5; ++i) {
                    view.draw(eye, f);
                    auto const done = view.latest_completed_frame();
                    ASSERT_TRUE(done && done->frame_id == view.last_recorded_frame_id());
                    auto const& plan = done->plan;
                    ASSERT_TRUE(plan.available());
                    ASSERT_EQ(plan.effective.software_primary(), f.software_primary());
                    if (mode == 2)
                        ASSERT_EQ(plan.effective.specular_indirect, scene::SpecularIndirect::RayTraced);
                    if (mode == 3) {
                        ASSERT_TRUE(plan.effective.path_transport);
                        ASSERT_EQ(done->path_samples_generated, 1U);
                    }
                    if (mode && i >= 5) {
                        ASSERT_TRUE(plan.executes(stages_to_time[mode]));
                        auto const cost = test::frame_cost(*done);
                        if (mode == 1) {
                            ASSERT_TRUE(plan.executes(Stage::Visibility));
                            ASSERT_EQ(plan.visibility.effective, FrameProvider::RayTracedShadows);
                            auto const shadow = cost.pass_ms[static_cast<unsigned>(Stage::Visibility)];
                            ASSERT_GT(shadow, 0.);
                            shadows.push_back(shadow);
                        }
                        auto const ms = cost.pass_ms[static_cast<unsigned>(stages_to_time[mode])];
                        ASSERT_GT(ms, 0.);
                        times.push_back(ms);
                    }
                    if (!mode && i == 4)
                        break;
                }
                if (!mode) {
                    device.wait_idle();
                    auto const memory = device.gpu_memory_snapshot();
                    auto       bytes = [&](Group group) { return memory.subsystem(group).allocated_bytes; };
                    EXPECT_EQ(before, 0U);
                    EXPECT_EQ(bytes(Group::RayTracing), before);
                    EXPECT_EQ(memory.subsystem(Group::RayTracing).peak_allocated_bytes, before);
                    std::cout << std::format(
                        "raster indexed={} textures={} geometry={} visibility={} material={} ray={} backing={} peak={}\n", indexed,
                        initial.texture_uploads, bytes(Group::Geometry), bytes(Group::Visibility), bytes(Group::Materials),
                        bytes(Group::RayTracing), memory.backing_bytes, memory.residency.peak_backing_bytes);
                } else {
                    print_times(pair, indexed, names[mode], times);
                    if (mode == 1)
                        print_times(pair, indexed, "shadow", shadows);
                }
                auto image = view.capture_linear(mode == 2 ? Output::Reflections : Output::Lighting);
                ASSERT_EQ(image.pixels.size(), width * height * 4U);
                double signal = 0;
                float  delta = 0;
                for (std::size_t j = 0; j < image.pixels.size(); ++j) {
                    auto const x = image.pixels[j];
                    ASSERT_TRUE(std::isfinite(x));
                    if (j % 4 != 3)
                        signal += std::abs(x);
                    if (arm)
                        delta = std::max(delta, std::abs(x - images[mode].pixels[j]));
                }
                // The coverage fixture has no glossy response at this pose.
                // Require a nonempty reflection workload on the other scenes.
                if (mode != 2 || name != "CompareAlphaCoverage")
                    ASSERT_GT(signal, .01);
                std::cout << std::format("image stage={} rgb_sum={} max_delta={}\n", names[mode], signal, delta);
                EXPECT_LE(delta, .0002F);
                if (!arm)
                    images[mode] = std::move(image);
                if (mode < 2) {
                    auto ids = view.capture_surface_ids();
                    ASSERT_TRUE(std::ranges::any_of(ids.pixels, [](auto id) { return id != 0; }));
                    if (arm)
                        EXPECT_TRUE(ids.pixels == identities[mode].pixels);
                    else
                        identities[mode] = std::move(ids);
                }
            }
            // Replay separately with atomics. Counters do not enter the timing samples.
            options.ray_counters = true;
            graphics::configure_graphics_diagnostics(options);
            for (unsigned mode : {2U, 3U}) {
                view.draw(eye, frames[mode]);
                auto const done = view.latest_completed_frame();
                ASSERT_TRUE(done && done->frame_id == view.last_recorded_frame_id());
                auto const& c = done->ray_counters;
                ASSERT_TRUE(c.instrumented && c.status == diagnostics::Status::Valid && !c.overflow);
                auto const& v = c.values;
                std::cout << std::format("trace stage={} nearest={} any={} triangle_tests={} rejected={} glossy={} continuations={}\n",
                                         names[mode], v[0], v[1], v[3], v[4], v[reflection_query_counter], v[10]);
                if (mode == 2 && !v[reflection_query_counter]) {
                    EXPECT_EQ(name, "CompareAlphaCoverage");
                    std::cout << "No glossy queries. Exclude this reflection timing.\n";
                } else {
                    EXPECT_GT(v[3], 0U);
                    EXPECT_GT(v[mode == 2 ? reflection_query_counter : 10U], 0U);
                }
                if ((mode == 3 && !masks.empty()) || (mode == 2 && name == "AlphaBlendModeTest"))
                    EXPECT_GT(v[4], 0U);
                if (arm)
                    EXPECT_EQ(v, counts[mode - 2]);
                else
                    counts[mode - 2] = v;
            }
            options.ray_counters = false;
            graphics::configure_graphics_diagnostics(options);
            if (!masks.empty() && pair == 0) {
                auto opaque = world;
                for (auto& row : opaque.sections)
                    row.material.alpha_cutoff = 0;
                view.set_capture_world(opaque, {&primary, 1});
                for (unsigned mode : {0U, 1U}) {
                    view.draw(eye, frames[mode]);
                    auto const solid = view.capture_surface_ids();
                    unsigned   cut = 0, kept = 0;
                    for (std::size_t i = 0; i < solid.pixels.size(); ++i)
                        if (masks.contains(solid.pixels[i])) {
                            if (solid.pixels[i] == identities[mode].pixels[i])
                                ++kept;
                            else
                                ++cut;
                        }
                    std::cout << std::format("mask stage={} kept={} holes={}\n", names[mode], kept, cut);
                    EXPECT_GT(cut, 0U);
                    EXPECT_GT(kept, 0U);
                }
            }
        }
    }
}
} // namespace
