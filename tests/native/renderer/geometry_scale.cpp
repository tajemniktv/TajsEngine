#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/render_fixture.h"
#include "engine/scene/geometry_fixture.h"

#include <chrono>
#include <cstdlib>
#include <cmath>
#include <format>
#include <iostream>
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
} // namespace
