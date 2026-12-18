#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include "engine/platform/image.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <numeric>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using Mode = scene::RayGeometryMode;
using Clock = std::chrono::steady_clock;
using Mesh = std::shared_ptr<assets::MeshAsset const>;

constexpr unsigned        width = 192, height = 128;
constexpr unsigned        warmup = 4, samples = 20;
constexpr unsigned        side = 32;
constexpr scene::EntityId moving = 0x1234'5678'0000'0001ULL, stationary = moving + 1;
using Series = std::array<double, samples>;

double median(Series values) {
    std::ranges::sort(values);
    return .5 * (values[samples / 2 - 1] + values[samples / 2]);
}

double p95(Series values) {
    std::ranges::sort(values);
    return values[(95U * samples - 1U) / 100U];
}

double elapsed_ms(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

// Alternate authored tangent signs while holding UVs fixed. Reconstructing the
// tangent from UVs or retaining the previous pose's attributes would be visible.
float tangent_sign(unsigned frame) { return frame % 2 ? -1.F : 1.F; }

Mesh panel(unsigned frame, Mesh const& previous) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->deformation_active = true;
    mesh->previous_pose_source = previous;
    mesh->previous_pose_valid = previous != nullptr;
    mesh->texcoord_mask = 1;
    mesh->min = {-2, -1.25F, 0};
    mesh->max = {2, 1.25F, 0};
    float const phase = float(frame) / float(warmup + samples) - .5F;
    for (unsigned y = 0; y <= side; ++y) {
        for (unsigned x = 0; x <= side; ++x) {
            unsigned const i = y * (side + 1) + x;
            float const    u = float(x) / side, v = float(y) / side;
            float const    sign = tangent_sign(frame);
            mesh->vertices.push_back({.position = {2.5F * (u - .5F) + phase * (.4F + .2F * v), 2.5F * (v - .5F), 0},
                                      .normal = {0, 0, -1},
                                      .uv = {u, v},
                                      .tangent = {sign, 0, 0, -sign},
                                      .color = {1, .4F + .5F * v, u, x < 4U ? 0.F : 1.F}});
            if (previous) {
                mesh->previous_positions.push_back(previous->vertices[i].position);
            }
            if (x != side && y != side) {
                mesh->indices.insert(mesh->indices.end(), {i, i + side + 1, i + 1, i + 1, i + side + 1, i + side + 2});
            }
        }
    }
    return mesh;
}

auto scene_fixture() {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto& light = world.lights.front().properties;
    light.shadows = true;
    light.direction = {-.35F, .3F, -1.F};
    light.intensity = 5.F;
    auto sheet = test::section(moving);
    test::set_translation(sheet, {-1.6F, 0, 0});
    sheet.primitive = 7;
    sheet.material.alpha_cutoff = .5F;
    sheet.material.base_color = {.9F, .12F, .03F};
    sheet.material.normal_texture.image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({1, 1, {192, 128, 238, 255}})});
    auto sphere = test::section(stationary, assets::PrimitiveKind::Sphere);
    test::set_scale(sphere, {-2.4F, 2.7F, 2.4F});
    test::set_translation(sphere, {1.55F, 0, 0});
    sphere.material.base_color = {.08F, .2F, .9F};
    auto wall = test::section(stationary + 1);
    test::set_scale(wall, {18, 12, .2F});
    test::set_translation(wall, {0, 0, 2});
    world.sections = {sheet, sphere, wall};
    return world;
}

// Measure just the moving BLAS independently of renderer publication. Index
// packed records by source identity since a fresh build may reorder its leaves.
void compare_builds(std::span<Mesh const> poses) {
    std::shared_ptr<RayBlas const> prior;
    Series                         builds{}, updates{};
    unsigned                       refits = 0;
    for (unsigned f = 0; f < poses.size(); ++f) {
        auto const& mesh = *poses[f];
        auto const  build = [&] {
            return build_ray_blas(mesh.vertices, mesh.indices, mesh.previous_positions, scene::RayBuildMethod::Median);
        };
        auto         start = Clock::now();
        auto const   rebuilt = build();
        double const build_ms = elapsed_ms(start);
        start = Clock::now();
        auto       next = prior ? prior->try_refit(mesh) : nullptr;
        bool const refitted = next != nullptr;
        if (!next) {
            next = build();
        }
        double const update_ms = elapsed_ms(start);
        if (f >= warmup) {
            builds[f - warmup] = build_ms;
            updates[f - warmup] = update_ms;
            refits += refitted ? 1U : 0U;
        }
        std::vector<RayGeometryTriangle const*> by_source(rebuilt->triangles().size());
        for (auto const& triangle : rebuilt->triangles()) {
            by_source.at(triangle.source_triangle) = &triangle;
        }
        ASSERT_EQ(next->triangles().size(), by_source.size());
        for (auto const& triangle : next->triangles()) {
            auto& original = by_source.at(triangle.source_triangle);
            ASSERT_NE(original, nullptr);
            ASSERT_TRUE(std::ranges::equal(std::as_bytes(std::span(original, 1)), std::as_bytes(std::span(&triangle, 1))));
            original = nullptr;
        }
        prior = std::move(next);
    }
    EXPECT_GT(refits, 0U);
    EXPECT_LT(refits, samples);
    std::cout << std::format("ray_update moving_triangles={} samples={} cpu_blas_build_p50_ms={:.6f} cpu_refit_policy_p50_ms={:.6f} "
                             "refits={} fallback_builds={} max_refits={}\n",
                             prior->triangles().size(), samples, median(builds), median(updates), refits, samples - refits,
                             RayBlas::max_refits);
}

struct Capture {
    SurfaceIdImage        ids;
    platform::LinearImage motion, normals, lighting;
};

void check_frame(Renderer& view, scene::EvaluatedStaticMeshSection const& sheet, unsigned f, Capture& reference, bool motion_valid = true) {
    // The centroid is inside only the chosen triangle. The short segment excludes the wall.
    auto witness = [&](unsigned triangle) {
        float x = sheet.transform._41, y = 0;
        for (auto index : std::span(sheet.mesh->indices).subspan(3U * triangle, 3U)) {
            auto const& p = sheet.mesh->vertices[index].position;
            x += p.x / 3.F;
            y += p.y / 3.F;
        }
        return view.trace_shadow_segment({x, y, -1}, {x, y, 1});
    };
    constexpr unsigned center_triangle = 2U * (side / 2 * side + side / 2);
    auto const         hit = witness(center_triangle);
    ASSERT_EQ(hit.status, ShadowSegmentStatus::Blocked);
    ASSERT_EQ(hit.entity, moving);
    ASSERT_EQ(hit.primitive, sheet.primitive);
    ASSERT_EQ(hit.source_triangle, center_triangle);
    ASSERT_EQ(witness(0).status, ShadowSegmentStatus::Clear);

    Capture  current{view.capture_surface_ids(), view.capture_linear(Output::MotionVectors), view.capture_linear(Output::Normals),
                     view.capture_linear()};
    unsigned moving_pixels = 0, static_pixels = 0;
    for (std::size_t i = 0; i < current.ids.pixels.size(); ++i) {
        auto const  id = current.ids.pixels[i];
        auto const* motion = current.motion.pixels.data() + 4 * i;
        if (id == moving) {
            ++moving_pixels;
            // Each vertex advances at least 0.4/24 m to the right, with a fixed camera.
            ASSERT_EQ(motion[3] > .5F, motion_valid);
            if (motion_valid)
                ASSERT_LT(motion[0], 0.F);
            // The one-texel normal map has a positive tangent-space X component.
            ASSERT_GT(current.normals.pixels[4 * i] * tangent_sign(f), .25F);
        } else if (id == stationary) {
            ++static_pixels;
            // Allow the same projection/half-float error as the deformation motion fixture.
            ASSERT_LT(std::abs(motion[0]) + std::abs(motion[1]), .00015F);
        }
    }
    ASSERT_GT(moving_pixels, 0U);
    ASSERT_GT(static_pixels, 0U);
    if (reference.ids.pixels.empty()) {
        reference = std::move(current);
        return;
    }
    ASSERT_TRUE(current.ids.pixels == reference.ids.pixels);
    // Compare each pose with its interleaved full rebuild, including motion validity
    // and roughness. Allow the same absolute rounding tolerance as traversal parity.
    auto const tolerance = [](float, float) { return .0002F; };
    test::require_close_images(current.motion, reference.motion, 4, tolerance, "Deformation motion");
    test::require_close_images(current.normals, reference.normals, 4, tolerance, "Normal map and roughness");
    test::require_close_images(current.lighting, reference.lighting, 3, tolerance, "Software lighting and shadows");
}

TEST(RendererRayUpdateComparisonGpu, MatchedDeformation) {
    graphics::Device device(test::validation());
    if (device.capabilities().resource_binding < D3D12_RESOURCE_BINDING_TIER_2 || !device.timestamp_frequency() ||
        !graphics::graphics_diagnostics_options().gpu_timestamps || device.diagnostics_status().gpu_validation) {
        GTEST_SKIP() << "Requires tier 2 bindings and GPU timestamps without GPU validation instrumentation.";
    }
    std::array<Mesh, warmup + samples> poses;
    for (unsigned f = 0; f < poses.size(); ++f) {
        poses[f] = panel(f, f ? poses[f - 1] : nullptr);
    }
    ASSERT_NO_FATAL_FAILURE(compare_builds(poses));
    auto                         world = scene_fixture();
    std::array<Capture, samples> baseline;
    for (auto const& [mode, name] :
         {std::pair{Mode::Rebuild, "rebuild"}, std::pair{Mode::Refit, "refit"}, std::pair{Mode::SplitDeformations, "split_pose"}}) {
        for (bool split : {false, true}) {
            SCOPED_TRACE(name);
            SCOPED_TRACE(split);
            FrameOptions options;
            options.capture_guides = true;
            options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
            options.technique = Technique::RayTraced;
            options.ambient_occlusion = false;
            options.ray_geometry_mode = mode;
            options.ray_build.split_triangles = split;
            options.ray_build.gpu_binary = false;
            Renderer view(device, test::shader_assets(), {}, options.descriptor_binding, RendererLifetime::WaitForIdle, mode,
                          options.ray_build);
            view.resize(width, height);
            Series        publication{}, primary{}, shadows{}, lighting{}, total{};
            unsigned      builds = 0, refits = 0, static_uploads = 0, pose_uploads = 0, tlas_refits = 0, tlas_builds = 0;
            std::uint64_t staged = 0, triangles_uploaded = 0;
            std::size_t   peak_atlas = 0;
            for (unsigned f = 0; f < poses.size(); ++f) {
                SCOPED_TRACE(f);
                world.sections.front().mesh = poses[f];
                auto const   before = device.upload_staging_stats().staged_bytes;
                auto const   start = Clock::now();
                auto const   update = test::publish(view, world, true);
                double const publish_ms = elapsed_ms(start);
                auto const   bytes = device.upload_staging_stats().staged_bytes - before;
                view.draw(world.camera, options);
                if (f < warmup) {
                    continue;
                }
                auto const frame = view.latest_completed_frame();
                ASSERT_TRUE(frame);
                ASSERT_EQ(frame->frame_id, view.last_recorded_frame_id());
                ASSERT_EQ(frame->status, diagnostics::Status::Valid);
                ASSERT_EQ(frame->gpu.status, diagnostics::Status::Valid);
                ASSERT_EQ(frame->plan.effective.ray_build, options.ray_build);
                ASSERT_EQ(frame->plan.effective.ray_geometry_mode, mode);
                ASSERT_EQ(frame->plan.primary.effective, FrameProvider::SoftwarePrimary);
                ASSERT_EQ(frame->plan.visibility.effective, FrameProvider::RayTracedShadows);
                ASSERT_EQ(update.ray_gpu_meshes, 0U);
                ASSERT_EQ(update.ray_blas_builds + update.ray_blas_refits, 1U);
                ASSERT_EQ(update.ray_static_atlas_uploaded, mode != Mode::SplitDeformations);
                ASSERT_EQ(update.ray_deformed_atlas_uploaded, mode == Mode::SplitDeformations);
                builds += update.ray_blas_builds;
                refits += update.ray_blas_refits;
                static_uploads += update.ray_static_atlas_uploaded;
                pose_uploads += update.ray_deformed_atlas_uploaded;
                tlas_refits += update.ray_tlas_refitted;
                tlas_builds += update.ray_tlas_rebuilt;
                peak_atlas = std::max(peak_atlas, update.ray_atlas_node_bytes + update.ray_atlas_triangle_bytes);
                staged += bytes;
                // Bound bytes include the unchanged static atlas. Only the pose triangle
                // records are transferred in split-pose mode. Both layouts store all attributes.
                triangles_uploaded += update.ray_deformed_atlas_uploaded ? update.ray_deformed_triangles * sizeof(RayGeometryTriangle)
                                                                         : update.ray_atlas_triangle_bytes;
                auto const& times = frame->timings;
                ASSERT_TRUE(times.measured(Stage::Surface) && times.measured(Stage::Visibility) && times.measured(Stage::Lighting));
                unsigned const i = f - warmup;
                publication[i] = publish_ms;
                primary[i] = times.stage(Stage::Surface);
                shadows[i] = times.stage(Stage::Visibility);
                lighting[i] = times.stage(Stage::Lighting);
                total[i] = std::accumulate(times.milliseconds.begin(), times.milliseconds.end(), 0.);
                ASSERT_NO_FATAL_FAILURE(check_frame(view, world.sections.front(), f, baseline[i]));
            }
            EXPECT_EQ(mode == Mode::Rebuild, refits == 0);
            EXPECT_GT(builds, 0U);
            EXPECT_GT(staged, triangles_uploaded);
            std::cout << std::format(
                "ray_update {}x{} {} primary_split={} pose_always_split={} api_validation={} builds={} refits={} "
                "tlas_refits={} tlas_builds={} primary_uploads={} pose_uploads={} peak_bound_atlas_B={} total_staged_B={} total_triangle_payload_B={} "
                "p50_ms cpu_publish={:.6f} gpu_primary={:.6f} gpu_shadows={:.6f} gpu_lighting={:.6f} gpu_pass_sum={:.6f} "
                "p95_ms cpu_publish={:.6f} gpu_pass_sum={:.6f}\n",
                width, height, name, split, mode == Mode::SplitDeformations, device.diagnostics_status().api_validation, builds, refits,
                tlas_refits, tlas_builds, static_uploads, pose_uploads, peak_atlas, staged, triangles_uploaded, median(publication),
                median(primary), median(shadows), median(lighting), median(total), p95(publication), p95(total));
        }
    }
}

// Short correctness sequence. All passes see the same poses, alpha-masked
// panel, mirrored rigid mesh, camera and point-in-time previous positions.
TEST(RendererGpuBvhGpu, CompressedRefitMatchesFreshBuildAcrossPoses) {
    graphics::Device device(test::validation());
    using Traversal = scene::RayTraversalMethod;
    using Order = scene::RayTraversalOrder;
    struct Variant {
        Traversal traversal;
        Mode      mode;
        bool      gpu;
        Order     order = Order::Octant;
    };
    constexpr std::array variants{
        Variant{Traversal::Compressed8, Mode::Rebuild, false},
        Variant{Traversal::Compressed8, Mode::Refit, false},
        Variant{Traversal::Compressed8, Mode::SplitDeformations, false},
        Variant{Traversal::Binary, Mode::Rebuild, true},
        Variant{Traversal::Compressed8, Mode::Rebuild, true},
        Variant{Traversal::Compressed8, Mode::Refit, true},
        Variant{Traversal::Compressed8, Mode::SplitDeformations, true},
        Variant{Traversal::Compact8, Mode::Refit, false},
        Variant{Traversal::Compact8, Mode::Refit, true},
        Variant{Traversal::Compact8, Mode::SplitDeformations, false},
        Variant{Traversal::Compact8, Mode::SplitDeformations, true},
        Variant{Traversal::Compact8, Mode::SplitDeformations, false, Order::NearFirst},
        Variant{Traversal::Compact8, Mode::SplitDeformations, true, Order::NearFirst},
    };
    std::array<Mesh, 4> poses;
    for (unsigned f = 0; f < poses.size(); ++f) {
        auto mesh = std::make_shared<assets::MeshAsset>(*panel(f, f ? poses[f - 1] : nullptr));
        for (auto& vertex : mesh->vertices) {
            // Expand across several group quantization cells as the panel moves.
            vertex.position.x += .08F * float(f) * (vertex.position.x + 1.6F);
        }
        if (f + 1U == poses.size()) {
            // Preserve the surface but change the index stream. A previous
            // pose is still available, yet its BLAS must not be refitted.
            std::rotate(mesh->indices.begin(), mesh->indices.begin() + 1, mesh->indices.begin() + 3);
            mesh->previous_pose_valid = false;
        }
        poses[f] = std::move(mesh);
    }
    std::array<Capture, 4>                   baseline;
    std::array<std::vector<std::uint8_t>, 4> visibility;
    for (auto const variant : variants) {
        auto         world = scene_fixture();
        FrameOptions options;
        options.capture_guides = true;
        options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
        options.technique = Technique::RayTraced;
        options.ambient_occlusion = false;
        options.ray_geometry_mode = variant.mode;
        options.ray_build.traversal = variant.traversal;
        options.ray_build.order = variant.order;
        options.ray_build.gpu_binary = variant.gpu;
        Renderer view(device, test::shader_assets(), {}, options.descriptor_binding, RendererLifetime::WaitForIdle, variant.mode,
                      options.ray_build);
        view.resize(width, height);
        for (unsigned f = 0; f < poses.size(); ++f) {
            SCOPED_TRACE(f);
            options.output = Output::Lighting;
            world.sections.front().mesh = poses[f];
            auto const before = device.upload_staging_stats().staged_bytes;
            auto const start = Clock::now();
            auto const update = test::publish(view, world, true);
            auto const publish_ms = elapsed_ms(start);
            view.draw(world.camera, options);
            auto const first_trace_ms = elapsed_ms(start);
            auto const frame = view.latest_completed_frame();
            ASSERT_TRUE(frame);
            ASSERT_EQ(frame->plan.primary.effective, FrameProvider::SoftwarePrimary);
            ASSERT_EQ(frame->plan.visibility.effective, FrameProvider::RayTracedShadows);
            ASSERT_EQ(frame->plan.effective.ray_build.traversal, variant.traversal);
            ASSERT_EQ(frame->plan.effective.ray_build.effective_order(), variant.order);
            bool const  compatible = f != 0 && f + 1U < poses.size();
            bool const  reused = compatible && variant.mode != Mode::Rebuild;
            auto const& primary = update.ray_atlas_update;
            auto const& pose_update = update.ray_pose_atlas_update;
            EXPECT_EQ(frame->geometry_updates.upload_bytes, primary.upload_bytes + pose_update.upload_bytes);
            EXPECT_EQ(frame->geometry_updates.gpu_copy_bytes, primary.gpu_copy_bytes + pose_update.gpu_copy_bytes);
            EXPECT_EQ(frame->geometry_updates.repacks,
                      unsigned(primary.action == RayAtlasAction::Repack) + unsigned(pose_update.action == RayAtlasAction::Repack));
            EXPECT_EQ(update.ray_gpu_meshes, variant.gpu ? update.ray_atlas_meshes : 0U);
            EXPECT_EQ(update.ray_gpu_fallback_meshes, 0U);
            auto const layouts = view.ray_mesh_layouts();
            EXPECT_EQ(layouts.size(), update.ray_atlas_meshes);
            auto const animated = std::ranges::find(layouts, moving, &RayMeshLayout::entity);
            ASSERT_NE(animated, layouts.end());
            EXPECT_EQ(animated->primitive, world.sections.front().primitive);
            EXPECT_EQ(animated->placements, 1U);
            EXPECT_EQ(animated->triangles, 2U * side * side);
            EXPECT_EQ(animated->traversal, variant.traversal);
            EXPECT_EQ(animated->gpu_built, variant.gpu);
            EXPECT_EQ(animated->gpu_refitted, variant.gpu && reused);
            EXPECT_EQ(animated->fallback, RayMeshFallback::None);
            EXPECT_EQ(update.ray_gpu_refit_meshes != 0U, variant.gpu && reused);
            EXPECT_EQ(update.ray_blas_refits != 0U, reused);
            EXPECT_EQ(update.ray_gpu_topology_bytes != 0U, variant.gpu && !reused);
            if (!variant.gpu && variant.mode == Mode::SplitDeformations && f != 0) {
                EXPECT_FALSE(update.ray_static_atlas_uploaded);
                EXPECT_TRUE(update.ray_deformed_atlas_uploaded);
                EXPECT_GT(update.ray_node_upload_bytes, 0U);
                EXPECT_LT(update.ray_node_upload_bytes, update.ray_atlas_node_bytes);
            } else {
                EXPECT_EQ(update.ray_node_upload_bytes, variant.gpu ? 0U : update.ray_atlas_node_bytes);
            }
            if (variant.gpu && (variant.traversal == Traversal::Compressed8 || variant.traversal == Traversal::Compact8)) {
                EXPECT_GT(update.ray_gpu_scratch_bytes, 0U);
                EXPECT_GT(update.ray_gpu_dispatches, 0U);
            }
            auto const staged = device.upload_staging_stats().staged_bytes - before;
            std::cout << "BLAS " << scene::ray_traversal_names[static_cast<unsigned>(variant.traversal)] << " gpu=" << variant.gpu
                      << " geometry=" << static_cast<unsigned>(frame->plan.effective.ray_geometry_mode) << " pose=" << f
                      << " refit_meshes=" << update.ray_gpu_refit_meshes << " publish_ms=" << publish_ms
                      << " pose_to_first_trace_ms=" << first_trace_ms << " static_staging_B=" << staged
                      << " topology_B=" << update.ray_gpu_topology_bytes << " node_upload_B=" << update.ray_node_upload_bytes
                      << " scratch_B=" << update.ray_gpu_scratch_bytes << " dispatches=" << update.ray_gpu_dispatches
                      << " order=" << scene::ray_order_names.at(static_cast<unsigned>(variant.order)) << " gpu_primary_ms=";
            if (frame->timings.measured(Stage::Surface))
                std::cout << frame->timings.stage(Stage::Surface);
            else
                std::cout << "unavailable";
            std::cout << '\n';
            ASSERT_NO_FATAL_FAILURE(check_frame(view, world.sections.front(), f, baseline[f], compatible));
            // Exercise the production masked any-hit path directly, independently
            // of the lighting comparison and the CPU segment oracle above.
            options.output = Output::Visibility;
            view.draw(world.camera, options);
            ASSERT_EQ(view.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
            auto const mask = view.capture();
            ASSERT_EQ(mask.size(), 4U * width * height);
            unsigned shadowed = 0;
            for (std::size_t p = 0; p < mask.size(); p += 4U)
                shadowed += mask[p] < 128U;
            EXPECT_GT(shadowed, 0U);
            EXPECT_LT(shadowed, width * height);
            if (visibility[f].empty())
                visibility[f] = mask;
            EXPECT_TRUE(mask == visibility[f]);
        }
    }
}
} // namespace
