#include "tests/support/environment.h"
#include "tests/support/primary_cases.h"
#include "engine/renderer/frame/capture_refinement.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/frame/settings_report.h"
#include "engine/renderer/visibility/indirect_draws.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace tajs::renderer;
using tajs::scene::DiffuseIndirect;
using tajs::scene::SpecularIndirect;
using Product = FrameProduct;
using Provider = FrameProvider;

using tajs::test::require;

void verify_dependencies(const FramePlan& plan) {
    auto const writes = plan.checked_writes();
    require(includes(writes, Product::DisplayImage), "The display must be recorded for this frame.");
    auto produced = plan.published;
    for (unsigned index = 0; index < static_cast<unsigned>(Stage::Count); ++index) {
        const auto& pass = plan.pass(static_cast<Stage>(index));
        if (pass.execute) {
            require(pass.required, "Every recorded pass must be required by the frame.");
            require(includes(produced, pass.reads), "A recorded pass requires a product without a producer.");
            produced = produced | pass.writes;
        }
    }
    require(includes(produced, Product::DisplayImage), "Every frame must produce a presentable display image.");
    if (plan.available()) {
        require(includes(produced, plan.output_product), "The available selected output must be produced.");
    }
}

TEST(RendererFramePlan, VertexAttributesKeepSoftwarePrimary) {
    FrameAvailability world{};
    world.has_instances = true;
    world.ray_scene = RaySceneStatus::Populated;
    for (auto output : attribute_outputs) {
        auto frame = geometry_fixture_options(output);
        frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
        auto const plan = make_frame_plan(frame, world);
        ASSERT_TRUE(plan.available());
        EXPECT_EQ(plan.primary.requested, Provider::SoftwarePrimary);
        EXPECT_EQ(plan.primary.effective, Provider::SoftwarePrimary);
        EXPECT_EQ(plan.primary.fallback, FrameFallback::None);
        EXPECT_TRUE(plan.executes(Stage::Materials));
        EXPECT_FALSE(plan.executes(Stage::Lighting));
        EXPECT_TRUE(frame_publication(frame).ray_scene);
    }
}

TEST(RendererFramePlan, RawVisibilityViewsRequireTriangleIds) {
    FrameAvailability world{};
    world.has_instances = true;
    struct ExpectedPreview {
        Output  output;
        Product reads;
    };
    for (auto const [output, expected_reads] : {
             ExpectedPreview{Output::VisibilityRow, Product::PrimitiveVisibility},
             ExpectedPreview{Output::PrimitiveId, Product::PrimitiveVisibility},
             ExpectedPreview{Output::FaceOrientation, Product::PrimitiveVisibility},
             ExpectedPreview{Output::PageResidency, Product::PrimitiveVisibility | Product::RasterScene},
             ExpectedPreview{Output::ClusterId, Product::PrimitiveVisibility | Product::RasterScene},
             ExpectedPreview{Output::ClusterHeight, Product::PrimitiveVisibility | Product::RasterScene},
         }) {
        SCOPED_TRACE(static_cast<int>(output));
        auto       frame = geometry_fixture_options(output);
        auto const plan = make_frame_plan(frame, world);
        ASSERT_TRUE(plan.available());
        EXPECT_EQ(plan.pass(Stage::Preview).reads, expected_reads);
        EXPECT_FALSE(plan.executes(Stage::Surface) || plan.executes(Stage::Lighting) || plan.executes(Stage::Materials));
        verify_dependencies(plan);
        auto check = [](FramePlan const& unavailable) {
            EXPECT_FALSE(unavailable.available());
            EXPECT_EQ(unavailable.output_producer.fallback, FrameFallback::TriangleVisibilityRequired);
            EXPECT_FALSE(unavailable.executes(Stage::DepthPrepass));
        };
        auto mixed = world;
        mixed.has_nontriangles = true;
        check(make_frame_plan(frame, mixed));
        auto ray_world = world;
        ray_world.ray_scene = RaySceneStatus::Populated;
        frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
        check(make_frame_plan(frame, ray_world));
    }
}

TEST(RendererFramePlan, GeometryFixtureIsolation) {
    FrameAvailability world{};
    world.has_instances = world.has_local_shadow_views = world.procedural_sky = true;
    world.ray_scene = RaySceneStatus::Populated;
    for (auto output : {Output::Depth, Output::SurfaceId}) {
        auto       frame = geometry_fixture_options(output);
        auto const publication = frame_publication(frame);
        EXPECT_FALSE(publication.ray_scene || publication.directional_casters || publication.local_casters);
        EXPECT_EQ(publication.mip_upload_kib, 0U);
        auto const plan = make_frame_plan(frame, world);
        ASSERT_TRUE(plan.available());
        bool const ids = output == Output::SurfaceId;
        EXPECT_EQ(plan.pass(Stage::DepthPrepass).writes, ids ? Product::CameraDepth | Product::PrimitiveVisibility : Product::CameraDepth);
        if (ids)
            EXPECT_EQ(plan.pass(Stage::Surface).writes, Product::SurfaceId);
        for (unsigned i = 0; i < static_cast<unsigned>(Stage::Count); ++i) {
            auto const stage = static_cast<Stage>(i);
            EXPECT_EQ(plan.pass(stage).required, stage == Stage::Culling || stage == Stage::DepthPrepass ||
                                                     (ids && stage == Stage::Surface) || stage == Stage::Preview)
                << i;
        }
        frame.capture_guides = true;
        auto const guides = make_frame_plan(frame, world);
        EXPECT_FALSE(guides.effective.depth_only);
        EXPECT_TRUE(guides.executes(Stage::Surface));
    }
}

TEST(RendererFramePlan, RasterGuideDemandAndResolveOwnership) {
    FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.technique = Technique::Off;
    frame.specular_indirect = SpecularIndirect::Off;
    frame.diffuse_indirect = DiffuseIndirect::Off;
    FrameAvailability scene{.has_instances = true};
    auto              plan = make_frame_plan(frame, scene);
    verify_dependencies(plan);
    EXPECT_EQ(plan.primary.effective, Provider::HardwareRaster);
    EXPECT_TRUE(plan.effective.visibility_buffer());
    EXPECT_TRUE(plan.has_camera_depth());
    EXPECT_FALSE(plan.executes(Stage::Surface));
    EXPECT_FALSE(plan.executes(Stage::MaterialResolve));
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::PrimitiveVisibility));
    frame.split_material_resolve = true;
    plan = make_frame_plan(frame, scene);
    verify_dependencies(plan);
    ASSERT_TRUE(plan.executes(Stage::MaterialResolve));
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::EvaluatedMaterial));
    EXPECT_TRUE(includes(plan.pass(Stage::MaterialResolve).reads, Product::PrimitiveVisibility));
    EXPECT_FALSE(includes(plan.pass(Stage::Lighting).reads, Product::PrimitiveVisibility));
    // A compact record can retain a single filtered surface. Averaging
    // lighting responses requires the original visibility input.
    auto comparison = frame;
    comparison.normal_comparison.filter = NormalFilter::Variance;
    auto filtered = make_frame_plan(comparison, scene);
    EXPECT_TRUE(filtered.executes(Stage::MaterialResolve));
    EXPECT_EQ(filtered.effective.normal_comparison.filter, NormalFilter::Variance);
    EXPECT_FALSE(same_temporal_lighting_inputs(plan.effective, filtered.effective));
    comparison.normal_comparison.relief = ReliefMode::Shadowed;
    auto const relief = make_frame_plan(comparison, scene);
    EXPECT_EQ(relief.effective.normal_comparison.relief, ReliefMode::Shadowed);
    EXPECT_FALSE(relief.executes(Stage::MaterialResolve));
    EXPECT_FALSE(same_temporal_lighting_inputs(filtered.effective, relief.effective));
    EXPECT_TRUE(settings_report(relief).effective.contains(R"("relief":"shadowed")"));
    auto connected = comparison;
    connected.normal_comparison.relief = ReliefMode::Connected;
    connected.light_selection = AnalyticLightSelection::ReceiverClusters;
    auto inputs = scene;
    inputs.receiver_lists_supported = inputs.local_shadow_mask_supported = true;
    for (auto technique : {Technique::Off, Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
        connected.technique = technique;
        auto const unavailable = make_frame_plan(connected, inputs);
        EXPECT_EQ(unavailable.effective.normal_comparison.relief,
                  technique == Technique::Off ? ReliefMode::Connected : ReliefMode::Current);
        auto ready = inputs;
        ready.ray_scene = RaySceneStatus::Populated;
        auto const selected = make_frame_plan(connected, ready);
        verify_dependencies(selected);
        EXPECT_EQ(selected.effective.normal_comparison.relief, maps_shadows(technique) ? ReliefMode::Current : ReliefMode::Connected);
        if (!maps_shadows(technique)) {
            EXPECT_FALSE(selected.executes(Stage::ReceiverLights));
            EXPECT_FALSE(selected.executes(Stage::LocalShadowMask));
            EXPECT_EQ(includes(selected.pass(Stage::Lighting).reads, Product::RayScene), traces_shadows(technique));
            EXPECT_EQ(selected.inline_local_shadows(), traces_shadows(technique));
            EXPECT_TRUE(settings_report(selected).effective.contains(R"("relief":"connected")"));
            ready.has_local_shadow_lights = false;
            auto const sun = make_frame_plan(connected, ready);
            EXPECT_EQ(sun.connected_sun_shadows(), traces_shadows(technique));
            EXPECT_FALSE(sun.inline_local_shadows());
            EXPECT_EQ(includes(sun.pass(Stage::Lighting).reads, Product::RayScene), traces_shadows(technique));
        }
    }
    connected.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    EXPECT_EQ(connected.comparison_for(Output::Lighting).relief, ReliefMode::Current);
    comparison.normal_comparison.relief = ReliefMode::Current;
    comparison.normal_comparison.filter = NormalFilter::Shaded;
    filtered = make_frame_plan(comparison, scene);
    verify_dependencies(filtered);
    EXPECT_EQ(filtered.effective.normal_comparison.filter, NormalFilter::Shaded);
    EXPECT_FALSE(filtered.executes(Stage::MaterialResolve));
    EXPECT_TRUE(includes(filtered.pass(Stage::Lighting).reads, Product::PrimitiveVisibility));
    comparison.normal_comparison.relief = ReliefMode::Shadowed;
    comparison.path_transport = true;
    EXPECT_EQ(make_frame_plan(comparison, scene).effective.normal_comparison.relief, ReliefMode::Current);
    EXPECT_EQ(make_frame_plan(comparison, scene).effective.normal_comparison.filter, NormalFilter::Current);
    select_frame_output(comparison, Output::DirectSpecular);
    EXPECT_EQ(make_frame_plan(comparison, scene).effective.normal_comparison.filter, NormalFilter::Shaded);
    select_frame_output(comparison, Output::BaseColor);
    EXPECT_EQ(make_frame_plan(comparison, scene).effective.normal_comparison.filter, NormalFilter::Current);
    frame.secondary.entries = 4096;
    auto const dormant = make_frame_plan(frame, scene);
    EXPECT_FALSE(dormant.effective.secondary.active());
    EXPECT_TRUE(dormant.executes(Stage::MaterialResolve));
    frame.secondary = {};
    frame.capture_guides = true;
    plan = make_frame_plan(frame, scene);
    EXPECT_EQ(plan.pass(Stage::Surface).writes, Product::SurfaceNormals | Product::MotionVectors);
    frame.capture_guides = false;
    frame.technique = Technique::RayTraced;
    scene.ray_scene = RaySceneStatus::Populated;
    plan = make_frame_plan(frame, scene);
    EXPECT_EQ(plan.pass(Stage::Surface).writes, Product::GeometricNormals);
    comparison.path_transport = false;
    select_frame_output(comparison, Output::Lighting);
    comparison.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    comparison.normal_comparison.hemisphere = HemisphereCorrection::Both;
    auto const traced = make_frame_plan(comparison, scene);
    ASSERT_EQ(traced.primary.effective, Provider::SoftwarePrimary);
    auto const report = settings_report(traced);
    EXPECT_TRUE(report.requested.contains(R"("relief":"shadowed")"));
    EXPECT_TRUE(report.effective.contains(R"("relief":"current")"));
    EXPECT_EQ(traced.requested.normal_comparison.relief, ReliefMode::Shadowed);
    EXPECT_EQ(traced.effective.normal_comparison.relief, ReliefMode::Current);
    EXPECT_EQ(traced.requested.normal_comparison.filter, NormalFilter::Shaded);
    EXPECT_EQ(traced.effective.normal_comparison.filter, NormalFilter::Current);
    EXPECT_EQ(traced.effective.normal_comparison.hemisphere, HemisphereCorrection::Both);
    comparison.normal_comparison.hemisphere = HemisphereCorrection::Current;
    EXPECT_FALSE(same_temporal_lighting_inputs(traced.effective, make_frame_plan(comparison, scene).effective));
    frame.output = Output::PathReference;
    frame.normal_comparison = {NormalFilter::Mean, HemisphereCorrection::Tilt, ReliefMode::Metric};
    plan = make_frame_plan(frame, scene);
    EXPECT_FALSE(plan.effective.normal_comparison.active());
    EXPECT_FALSE(plan.executes(Stage::MaterialResolve));
    EXPECT_FALSE(plan.executes(Stage::Surface));
    EXPECT_FALSE(plan.effective.visibility_buffer());
    EXPECT_EQ(plan.primary.effective, Provider::SoftwarePrimary);
}

TEST(RendererFramePlan, ShadowlessReceiversKeepDirectLightingWithoutVisibilityWork) {
    FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.specular_indirect = SpecularIndirect::Off;
    frame.diffuse_indirect = DiffuseIndirect::Off;
    FrameAvailability scene{
        .ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_local_shadow_lights = false, .has_shadow_casting_sun = false};
    for (auto method : {Technique::RayTraced, Technique::Hard, Technique::Filtered, Technique::ContactHardening}) {
        frame.technique = method;
        auto plan = make_frame_plan(frame, scene);
        verify_dependencies(plan);
        EXPECT_TRUE(plan.executes(Stage::Lighting));
        EXPECT_TRUE(plan.analytic_lighting_enabled());
        EXPECT_EQ(plan.requested.technique, method);
        EXPECT_EQ(plan.effective.technique, Technique::Off);
        EXPECT_FALSE(frame_publication(frame, false, false).ray_scene);
        for (auto stage : {Stage::Shadow, Stage::LocalShadows, Stage::Visibility, Stage::LocalShadowMask, Stage::ShadowCulling})
            EXPECT_FALSE(plan.pass(stage).required);
        auto local = scene;
        local.has_local_shadow_lights = true;
        local.has_local_shadow_views = true;
        auto active = make_frame_plan(frame, local);
        verify_dependencies(active);
        EXPECT_FALSE(active.pass(Stage::Shadow).required);
        EXPECT_FALSE(active.pass(Stage::Visibility).required);
        EXPECT_EQ(active.pass(Stage::LocalShadows).required, maps_shadows(method));
        EXPECT_EQ(active.trace_local_shadows, traces_shadows(method));
    }
    frame.output = Output::Visibility;
    auto clear = make_frame_plan(frame, scene);
    verify_dependencies(clear);
    EXPECT_EQ(clear.effective.technique, Technique::Off);
    EXPECT_EQ(clear.pass(Stage::Visibility).reads, Product::None);
}

TEST(RendererFramePlan, LocalShadowTraversalIsIndependentOfPrimaryAndDirectionalQueries) {
    FrameOptions frame;
    frame.technique = Technique::RayTraced;
    FrameAvailability ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_local_shadow_lights = false};
    for (auto primary : tajs::test::primary_cases) {
        primary.apply(frame);
        for (auto local : {false, true}) {
            ready.has_local_shadow_lights = local;
            auto const plan = make_frame_plan(frame, ready);
            verify_dependencies(plan);
            ASSERT_TRUE(plan.executes(Stage::Lighting));
            EXPECT_TRUE(includes(plan.pass(Stage::Visibility).reads, Product::RayScene));
            EXPECT_EQ(plan.ray_counter_stage(), frame.visibility_buffer() ? Stage::Visibility : Stage::Count);
            EXPECT_EQ(plan.trace_local_shadows, local);
            EXPECT_EQ(includes(plan.pass(Stage::Lighting).reads, Product::RayScene), local || frame.software_primary());
        }
    }
    tajs::test::visibility_buffer.apply(frame);
    frame.shadow_receiver = ShadowReceiverRequest{2, 1, 0};
    EXPECT_EQ(make_frame_plan(frame, ready).ray_counter_stage(), Stage::Count);
    frame.shadow_receiver.reset();
    frame.ray_ambient_occlusion = true;
    EXPECT_EQ(make_frame_plan(frame, ready).ray_counter_stage(), Stage::Occlusion);
    frame.ray_ambient_occlusion = false;
    ready.has_shadow_casting_sun = false;
    EXPECT_EQ(make_frame_plan(frame, ready).ray_counter_stage(), Stage::Count);
    ready.has_shadow_casting_sun = true;
    ready.ray_scene = RaySceneStatus::Unavailable;
    EXPECT_FALSE(make_frame_plan(frame, ready).trace_local_shadows);
    EXPECT_EQ(make_frame_plan(frame, ready).ray_counter_stage(), Stage::Count);
    ready.ray_scene = RaySceneStatus::Populated;
    frame.technique = Technique::Hard;
    EXPECT_FALSE(make_frame_plan(frame, ready).trace_local_shadows);
    EXPECT_EQ(make_frame_plan(frame, ready).ray_counter_stage(), Stage::Count);
}

TEST(RendererFramePlan, OpaqueLocalShadowMaskUsesOnlyReceiverInputs) {
    FrameOptions frame{.technique = Technique::RayTraced};
    tajs::test::visibility_buffer.apply(frame);
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated,
                            .has_instances = true,
                            .has_local_shadow_views = true,
                            .has_view_layers = true,
                            .local_shadow_mask_supported = true};
    auto              plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    ASSERT_TRUE(plan.executes(Stage::LocalShadowMask));
    EXPECT_TRUE(plan.trace_local_shadows);
    EXPECT_FALSE(plan.inline_local_shadows());
    EXPECT_EQ(plan.pass(Stage::LocalShadowMask).writes, Product::LocalShadowMask);
    EXPECT_EQ(plan.pass(Stage::LocalShadowMask).reads,
              Product::RasterScene | Product::PrimitiveVisibility | Product::CameraDepth | Product::RayScene);
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::LocalShadowMask | Product::Visibility));
    EXPECT_FALSE(includes(plan.pass(Stage::Lighting).reads, Product::RayScene));
    EXPECT_TRUE(includes(plan.pass(Stage::ViewLayers).reads, Product::RayScene));
    EXPECT_FALSE(includes(plan.pass(Stage::ViewLayers).reads, Product::LocalShadowMask));

    tajs::test::visibility_buffer.apply(frame);
    frame.light_selection = AnalyticLightSelection::ReceiverClusters;
    world.has_view_layers = false;
    world.receiver_lists_supported = true;
    EXPECT_FALSE(plan.pass(Stage::LocalShadows).required);
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    ASSERT_TRUE(plan.executes(Stage::ReceiverLights));
    ASSERT_TRUE(plan.executes(Stage::LocalShadowMask));
    EXPECT_FALSE(plan.executes(Stage::LocalShadows));
    EXPECT_EQ(plan.pass(Stage::LocalShadowMask).reads,
              Product::RasterScene | Product::PrimitiveVisibility | Product::CameraDepth | Product::RayScene | Product::ReceiverLights);
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::LocalShadowMask | Product::ReceiverLights));
    EXPECT_FALSE(includes(plan.pass(Stage::Lighting).reads, Product::RayScene));
}

TEST(RendererFramePlan, LocalShadowMaskAdmissionPreservesInlineAndInactivePaths) {
    FrameOptions      frame{.technique = Technique::RayTraced};
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    auto              check_inline = [&] {
        auto const plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        EXPECT_EQ(plan.effective.technique, Technique::RayTraced);
        EXPECT_TRUE(plan.inline_local_shadows());
        EXPECT_FALSE(plan.pass(Stage::LocalShadowMask).required);
        EXPECT_FALSE(includes(plan.pass(Stage::Lighting).reads, Product::LocalShadowMask));
        EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::RayScene));
    };
    check_inline();
    world.local_shadow_mask_supported = true;
    EXPECT_TRUE(make_frame_plan(frame, world).executes(Stage::LocalShadowMask));
    frame.shadow_receiver.emplace();
    check_inline();
    frame.shadow_receiver.reset();
    world.has_nontriangles = true;
    check_inline();
    world.has_nontriangles = false;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    check_inline();

    tajs::test::visibility_buffer.apply(frame);
    world.has_local_shadow_lights = false;
    auto const directional = make_frame_plan(frame, world);
    verify_dependencies(directional);
    EXPECT_FALSE(directional.pass(Stage::LocalShadowMask).required);
    EXPECT_FALSE(directional.inline_local_shadows());
    EXPECT_TRUE(includes(directional.pass(Stage::Visibility).reads, Product::RayScene));
    world.has_local_shadow_lights = true;
    frame.technique = Technique::Hard;
    EXPECT_FALSE(make_frame_plan(frame, world).pass(Stage::LocalShadowMask).required);
    frame.output = Output::PathReference;
    EXPECT_FALSE(make_frame_plan(frame, world).pass(Stage::LocalShadowMask).required);
}

TEST(RendererFramePlan, ProjectMethodsRoundTripAndStayOutOfReference) {
    using namespace tajs;
    auto settings = scene::decode_render_settings(R"({
        "light_selection":"receiver_clusters","split_material_resolve":true,
        "gpu_occlusion_culling":true,"depth_prediction":"ordered_prefix",
        "secondary_hits":true,"secondary_entries":8192,"secondary_measure":true,
        "secondary_reduce_normals":true,"reproject_light_proposals":true
    })");
    settings = scene::decode_render_settings(scene::encode_render_settings(settings));
    auto frame = frame_options(settings);
    EXPECT_EQ(frame.depth_prediction, DepthPrediction::OrderedPrefix);
    EXPECT_EQ(frame.light_selection, AnalyticLightSelection::ReceiverClusters);
    EXPECT_TRUE(frame.split_material_resolve);
    EXPECT_TRUE(frame.reproject_light_proposals);
    EXPECT_EQ(frame.secondary, (SecondaryHitOptions{8192, true, true}));
    select_frame_output(frame, Output::PathReference);
    EXPECT_FALSE(frame.secondary.active());
    EXPECT_FALSE(frame.split_material_resolve);
    EXPECT_FALSE(frame.reproject_light_proposals);
    EXPECT_EQ(frame.light_selection, AnalyticLightSelection::None);
    select_frame_output(frame, Output::Lighting);
    EXPECT_EQ(frame.secondary, (SecondaryHitOptions{8192, true, true}));
    settings.secondary_hits = false;
    EXPECT_FALSE(frame_options(settings).secondary.active());
    EXPECT_EQ(scene::decode_render_settings(scene::encode_render_settings(settings)).secondary_entries, 8192U);
}

TEST(RendererFramePlan, DormantChoicesSurviveRoundTripWithoutRequestingWork) {
    using namespace tajs;
    auto       settings = scene::decode_render_settings(R"({
        "shadows_enabled":false, "shadow_method":"ray_traced",
        "diffuse_indirect_enabled":false, "diffuse_indirect":"probes", "probe_radius_m":17,
        "specular_indirect_enabled":false, "specular_indirect":"ray_traced", "reflection_range_m":23,
        "reconstruction_enabled":false, "reconstruction_method":"fsr", "fsr_quality":"performance",
        "fsr_sharpening_enabled":false, "fsr_sharpness":0.75, "geometry_detail":"high",
        "mesh_page_budget_kib":4096, "static_mesh_lod_error_pixels":0.5, "material_mip_upload_kib":500,
        "ray_instance_rebuild_percent":25
    })");
    auto const stored = scene::encode_render_settings(settings);
    settings = scene::decode_render_settings(stored);
    auto const inactive = [&](std::string_view key) { return tajs::renderer::ProjectRenderPlan(settings).inactive_reason(key); };
    for (auto key : {"shadow_method", "diffuse_indirect", "probe_radius_m", "specular_indirect", "reflection_range_m",
                     "reconstruction_method", "fsr_quality", "fsr_sharpness", "geometry_detail", "ray_instance_rebuild_percent"}) {
        SCOPED_TRACE(key);
        EXPECT_FALSE(inactive(key).empty());
    }
    auto const request = frame_options(settings);
    EXPECT_FALSE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    EXPECT_FALSE(frame_needs_ray_scene(request));
    EXPECT_EQ(request.ray_build.instance_rebuild_percent, 0U);
    EXPECT_EQ(request.material_mip_upload_kib, 0U);
    FrameAvailability ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .fsr_available = true};
    auto const        off = make_frame_plan(request, ready);
    verify_dependencies(off);
    for (auto stage : {Stage::Visibility, Stage::Shadow, Stage::Probes, Stage::Occlusion, Stage::Reflections, Stage::Composition,
                       Stage::Reconstruction, Stage::Upscaling})
        EXPECT_FALSE(off.pass(stage).required);
    EXPECT_EQ(off.effective.static_mesh_lod_error_pixels, 0.F);
    EXPECT_EQ(off.effective.mesh_page_budget_kib, 0U);
    EXPECT_TRUE(off.effective.direct_diffuse && off.effective.direct_specular);
    for (auto key : {"shadows_enabled", "diffuse_indirect_enabled", "specular_indirect_enabled", "reconstruction_enabled",
                     "static_mesh_lod_enabled", "mesh_paging_enabled", "ray_instance_rebuild_enabled"})
        ASSERT_TRUE(scene::edit_render_setting(settings, key, "true"));
    auto const on = make_frame_plan(frame_options(settings), ready);
    verify_dependencies(on);
    EXPECT_EQ(on.visibility.effective, Provider::RayTracedShadows);
    EXPECT_EQ(on.diffuse.effective, Provider::DiffuseProbes);
    EXPECT_EQ(on.specular.effective, Provider::RayTracedReflections);
    EXPECT_EQ(on.effective.fsr_quality, 4U);
    EXPECT_EQ(on.effective.fsr_sharpness, 0.F);
    EXPECT_EQ(on.effective.probe_radius, 17.F);
    EXPECT_EQ(on.effective.reflection_range, 23.F);
    EXPECT_EQ(on.requested.ray_build.instance_rebuild_percent, 25U);
    EXPECT_EQ(on.effective.mesh_page_budget_kib, 131072U);
    EXPECT_EQ(on.effective.static_mesh_lod_error_pixels, 1.F);
    settings.fsr_sharpening_enabled = true;
    settings.geometry_detail = scene::RenderQuality::Custom;
    auto const custom = make_frame_plan(frame_options(settings), ready);
    EXPECT_EQ(custom.effective.fsr_sharpness, 0.75F);
    EXPECT_EQ(custom.effective.static_mesh_lod_error_pixels, 0.5F);
    EXPECT_EQ(custom.effective.mesh_page_budget_kib, 4096U);
    settings.lighting_transport = scene::LightingTransport::Path;
    auto const path = make_frame_plan(frame_options(settings), ready);
    EXPECT_EQ(path.effective.technique, Technique::RayTraced);
    EXPECT_EQ(path.requested.technique, Technique::RayTraced);
    EXPECT_FALSE(path.pass(Stage::Shadow).required);
    EXPECT_FALSE(path.pass(Stage::Probes).required);
}

TEST(RendererFramePlan, PrimaryVisibilityIsIndependentOfTransportOwnership) {
    FrameAvailability const ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_view_layers = true};
    for (auto method : tajs::test::primary_cases) {
        for (bool paths : {false, true}) {
            FrameOptions frame;
            method.apply(frame);
            auto const primary = frame.software_primary() ? Provider::SoftwarePrimary : Provider::HardwareRaster;
            frame.path_transport = paths;
            frame.diffuse_indirect = DiffuseIndirect::Probes;
            frame.specular_indirect = SpecularIndirect::RayTraced;
            frame.direct_specular = false;
            auto const plan = make_frame_plan(frame, ready);
            ASSERT_TRUE(plan.available());
            verify_dependencies(plan);
            EXPECT_EQ(plan.primary, (ProviderChoice{primary, primary, FrameFallback::None}));
            EXPECT_EQ(plan.output_producer.effective, paths ? Provider::PathIntegration : Provider::SurfaceLighting);
            EXPECT_EQ(plan.path_uses_surface(), paths && !frame.software_primary());
            EXPECT_EQ(plan.transport.owner(TransportTerm::DirectSpecular), "off");
            EXPECT_EQ(plan.transport.owner(TransportTerm::IndirectSpecular), paths ? "path" : "surface");
            EXPECT_EQ(plan.transport.owner(TransportTerm::DirectDiffuse), paths ? "path" : "surface");
            EXPECT_EQ(plan.transport.support(transport_terms(frame)), TransportSupport::Supported);
            EXPECT_EQ(plan.executes(Stage::Reference), paths);
            for (auto stage : {Stage::Lighting, Stage::Probes, Stage::Reflections, Stage::Composition, Stage::ViewLayers})
                EXPECT_EQ(plan.pass(stage).required, !paths);
        }
    }
}

TEST(RendererFramePlan, RejectUnsupportedPartitionsAndOverlappingWork) {
    FrameAvailability const ready{.ray_scene = RaySceneStatus::Populated, .reference_cached = true};
    FrameOptions            frame;
    frame.path_transport = true;
    auto plan = make_frame_plan(frame, ready);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.executes(Stage::Reference));
    auto const diffuse = transport_bit(TransportTerm::IndirectDiffuse);
    auto const required = transport_terms(frame);
    plan.transport.surface = diffuse;
    EXPECT_EQ(plan.transport.support(required), TransportSupport::Overlap);
    EXPECT_THROW((void)plan.checked_writes(), std::logic_error);
    plan.transport.paths &= ~diffuse;
    EXPECT_EQ(plan.transport.support(required), TransportSupport::SplitUnavailable);
    EXPECT_THROW((void)plan.checked_writes(), std::logic_error);
    plan.transport.surface = 0;
    EXPECT_EQ(plan.transport.support(required), TransportSupport::IncorrectCoverage);
    EXPECT_THROW((void)plan.checked_writes(), std::logic_error);
    plan.transport.paths = required;
    plan.passes[static_cast<unsigned>(Stage::Occlusion)] = make_frame_plan({}, ready).pass(Stage::Occlusion);
    ASSERT_TRUE(plan.pass(Stage::Occlusion).required);
    EXPECT_THROW((void)plan.checked_writes(), std::logic_error);
}

void expect_reference_plan_invariants(FramePlan const& plan) {
    EXPECT_EQ(plan.primary.effective, Provider::SoftwarePrimary);
    EXPECT_EQ(plan.output_product, Product::ReferenceRadiance);
    EXPECT_FALSE(plan.path_uses_surface());
    EXPECT_FALSE(plan.effective.visibility_buffer());
    EXPECT_FALSE(plan.effective.secondary.active());
    EXPECT_TRUE(plan.executes(Stage::Reference));
    for (auto stage : {Stage::Surface, Stage::Denoise, Stage::Lighting, Stage::Occlusion, Stage::Probes, Stage::Reflections,
                       Stage::Reconstruction, Stage::Upscaling, Stage::PresentationInputs, Stage::Composition}) {
        EXPECT_FALSE(plan.executes(stage)) << static_cast<int>(stage);
    }
}

TEST(RendererFramePlan, ReferenceIsolatesTransportInputsAndSampling) {
    using namespace tajs;
    // All nine radiance terms (background + 8 optional lobes), matching EveryContributionSubsetHasExactlyOneOwner.
    constexpr unsigned all_reference_transport_terms = 511U;
    FrameOptions       frame;
    frame.output = Output::PathReference;
    tajs::test::visibility_buffer.apply(frame);
    frame.indirect_debug = IndirectDebug::DiffuseWeights;
    frame.shadow_receiver.emplace();
    frame.direct_light_sampling = scene::DirectLightSampling::ReservoirReuse;
    frame.reproject_light_proposals = frame.reference_denoise = frame.temporal_antialiasing = true;
    frame.frame_generation = frame.eye_adaptation = true;
    frame.fsr_quality = 1;
    frame.secondary.entries = 4096;
    frame.light_selection = AnalyticLightSelection::WorldAllHits;
    frame.surface_emission = false;
    auto plan = make_frame_plan(frame, {.ray_scene = RaySceneStatus::Populated, .has_instances = true, .fsr_available = true});
    ASSERT_TRUE(plan.available());
    verify_dependencies(plan);
    expect_reference_plan_invariants(plan);
    EXPECT_TRUE(plan.requested.visibility_buffer());
    EXPECT_FALSE(plan.requested.path_transport);
    EXPECT_EQ(plan.transport.surface, 0U);
    EXPECT_EQ(plan.transport.paths, all_reference_transport_terms);
    EXPECT_EQ(plan.effective.direct_light_sampling, scene::DirectLightSampling::Exhaustive);
    EXPECT_FALSE(plan.effective.shadow_receiver);
    auto const reasons = plan.fallback_reasons();
    EXPECT_TRUE(std::ranges::contains(reasons, FrameFallback::ReferenceSampling));
    EXPECT_TRUE(std::ranges::contains(reasons, FrameFallback::ReferenceDiagnostics));
    plan.effective.reference_denoise = true;
    EXPECT_THROW((void)plan.checked_writes(), std::logic_error);
    plan.effective.reference_denoise = false;
    plan.effective.direct_light_sampling = frame.direct_light_sampling;
    EXPECT_THROW((void)plan.checked_writes(), std::logic_error);
}

TEST(RendererFramePlan, CoverageLimitationsFollowConsumers) {
    using enum FrameFallback;
    FrameAvailability facts{.ray_scene = RaySceneStatus::Populated,
                            .has_instances = true,
                            .has_medium_interfaces = true,
                            .has_explicit_optical_interfaces = true,
                            .has_unsupported_reflection_lobes = true};
    FrameOptions      frame;
    frame.specular_indirect = SpecularIndirect::RayTraced;
    auto reasons = make_frame_plan(frame, facts).fallback_reasons();
    for (auto reason : {UnsupportedMedia, ApproximateOpticalInterfaces, UnsupportedReflectionLobes})
        EXPECT_TRUE(std::ranges::contains(reasons, reason));
    frame.path_transport = true;
    reasons = make_frame_plan(frame, facts).fallback_reasons();
    for (auto reason : {UnsupportedMedia, ApproximateOpticalInterfaces, UnsupportedReflectionLobes})
        EXPECT_FALSE(std::ranges::contains(reasons, reason));
    facts.has_nontriangles = true;
    EXPECT_FALSE(make_frame_plan(frame, facts).available());
    frame.participating_media = false;
    reasons = make_frame_plan(frame, facts).fallback_reasons();
    EXPECT_TRUE(std::ranges::contains(reasons, NonTriangleRayCoverage));
    frame.output = Output::Normals;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    EXPECT_FALSE(std::ranges::contains(make_frame_plan(frame, facts).fallback_reasons(), NonTriangleRayCoverage));
}

TEST(RendererFramePlan, ProductVersionsFollowPhysicalRecording) {
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_view_layers = true};
    FrameOptions      frame;
    frame.technique = Technique::Off;
    frame.temporal_antialiasing = true;
    auto plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.pass(Stage::Visibility).required);
    EXPECT_FALSE(includes(plan.pass(Stage::Lighting).reads, Product::Visibility));
    EXPECT_TRUE(includes(plan.pass(Stage::Surface).writes, Product::OpaqueSurfaceId));
    EXPECT_EQ(plan.pass(Stage::Composition).writes, Product::OpaqueRadiance);
    EXPECT_TRUE(includes(plan.pass(Stage::ViewLayers).reads, Product::OpaqueRadiance | Product::OpaqueSurfaceId));
    EXPECT_EQ(plan.pass(Stage::ViewLayers).writes, Product::SurfaceId | Product::CompositedRadiance);
    EXPECT_TRUE(includes(plan.pass(Stage::Reconstruction).reads, Product::CompositedRadiance | Product::SurfaceId));
    frame.output = Output::Visibility;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.executes(Stage::Visibility));
    EXPECT_EQ(plan.visibility.effective, Provider::UnoccludedLights);

    frame.output = Output::Lighting;
    tajs::test::visibility_buffer.apply(frame);
    frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::Enabled;
    world.has_view_layers = false;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(includes(plan.published, Product::PreviousDepthPyramid));
    EXPECT_EQ(plan.pass(Stage::DepthPrepass).writes, Product::PredictedDepth);
    EXPECT_TRUE(includes(plan.pass(Stage::OcclusionCulling).writes, Product::CameraDepth | Product::PrimitiveVisibility));
    EXPECT_FALSE(includes(plan.pass(Stage::Surface).writes, Product::CameraDepth));
    plan.disable_depth_prediction();
    verify_dependencies(plan);
    EXPECT_FALSE(includes(plan.published, Product::PreviousDepthPyramid));
    EXPECT_EQ(plan.pass(Stage::DepthPrepass).writes, Product::CameraDepth | Product::PrimitiveVisibility);
    EXPECT_EQ(plan.pass(Stage::DepthPyramid).reads, Product::CameraDepth);
    EXPECT_EQ(plan.pass(Stage::OcclusionCulling).writes, Product::OcclusionVisibleInstances);
}

TEST(RendererFramePlan, RejectConflictingMissingAndStaleProducts) {
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    FrameOptions      frame;
    auto              plan = make_frame_plan(frame, world);
    plan.passes[static_cast<unsigned>(Stage::Lighting)].writes = Product::SurfaceId;
    EXPECT_THROW(static_cast<void>(plan.checked_writes()), std::logic_error);
    plan = make_frame_plan(frame, world);
    plan.passes[static_cast<unsigned>(Stage::Surface)].reads = Product::Lighting;
    EXPECT_THROW(static_cast<void>(plan.checked_writes()), std::logic_error);
    plan = make_frame_plan(frame, world);
    plan.passes[static_cast<unsigned>(Stage::Shadow)].execute = false;
    EXPECT_THROW(static_cast<void>(plan.checked_writes()), std::logic_error);
    frame.output = Output::PathReference;
    plan = make_frame_plan(frame, world);
    plan.set_reference_cached(false);
    verify_dependencies(plan);
    EXPECT_TRUE(includes(plan.checked_writes(), Product::ReferenceRadiance));
    plan.set_reference_cached(true);
    verify_dependencies(plan);
    EXPECT_FALSE(includes(plan.checked_writes(), Product::ReferenceRadiance));
    plan.set_reference_cached(false);
    verify_dependencies(plan);
    EXPECT_TRUE(includes(plan.checked_writes(), Product::ReferenceRadiance));
}

TEST(RendererFramePlan, SkyRadianceIsSharedAcrossProviders) {
    for (bool path : {false, true}) {
        for (bool cached : {false, true}) {
            FrameAvailability world{
                .ray_scene = RaySceneStatus::Populated, .has_instances = true, .procedural_sky = true, .atmosphere_cached = cached};
            FrameOptions options;
            options.path_transport = path;
            auto const plan = make_frame_plan(options, world);
            verify_dependencies(plan);
            EXPECT_EQ(plan.executes(Stage::Atmosphere), !cached);
            EXPECT_TRUE(includes(plan.pass(path ? Stage::Reference : Stage::Sky).reads, Product::SkyRadiance));
        }
    }
}

void verify_unknown_shadow_technique() {
    FrameOptions options;
    options.technique = static_cast<Technique>(-1);
    for (auto output : {Output::Lighting, Output::Visibility, Output::Reflections}) {
        options.output = output;
        const auto plan = make_frame_plan(options, {});
        verify_dependencies(plan);
        require(!plan.available() && !plan.executes(Stage::Visibility) && !plan.executes(Stage::Lighting),
                "A visibility-dependent output with an unknown technique must report unavailable and produce a preview.");
    }
    options.output = Output::Depth;
    require(make_frame_plan(options, {}).available(), "A depth preview should ignore the shadow technique.");
}

void verify_minimal_views() {
    FrameOptions            options;
    const FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_local_shadow_views = true};
    options.output = Output::ShadowMap;
    auto plan = make_frame_plan(options, world);
    require(plan.executes(Stage::Shadow) && !plan.executes(Stage::LocalShadows),
            "Shadow depth should update only the selected directional map.");
    require(!plan.executes(Stage::Surface) && !plan.executes(Stage::Culling) && !plan.executes(Stage::Visibility),
            "A shadow depth preview should not run any camera passes.");
    auto cached = world;
    cached.directional_shadow_cached = true;
    plan = make_frame_plan(options, cached);
    require(plan.pass(Stage::Shadow).required && !plan.executes(Stage::Shadow) && includes(plan.published, Product::DirectionalShadow),
            "A cached directional shadow must satisfy the preview without an update.");

    options.output = Output::BaseColor;
    plan = make_frame_plan(options, world);
    require(plan.executes(Stage::Culling) && plan.executes(Stage::DepthPrepass) && !plan.executes(Stage::Surface) &&
                includes(plan.pass(Stage::Materials).reads, Product::PrimitiveVisibility | Product::CameraDepth) &&
                plan.executes(Stage::Materials) && !plan.executes(Stage::Lighting) && !plan.pass(Stage::Shadow).required,
            "A material preview needs camera depth and geometry, with no lighting dependencies.");

    options.output = Output::ProbeDiffuse;
    plan = make_frame_plan(options, world);
    require(plan.uses_probes && plan.executes(Stage::Probes) && plan.executes(Stage::Lighting) && !plan.executes(Stage::Occlusion) &&
                !plan.executes(Stage::Shadow) && !plan.executes(Stage::Visibility),
            "The diffuse-probe diagnostic should be an isolated lighting product.");
    plan.set_probes_cached(true);
    require(!plan.executes(Stage::Probes) && includes(plan.published, Product::ProbeAtlas),
            "Probe preparation must expose a valid cached atlas.");
    plan.set_probes_cached(false);
    require(plan.executes(Stage::Probes) && !includes(plan.published, Product::ProbeAtlas), "A stale probe atlas must be produced again.");

    options.output = Output::Reflections;
    options.specular_indirect = SpecularIndirect::Environment;
    plan = make_frame_plan(options, world);
    require(plan.executes(Stage::Lighting) && plan.executes(Stage::Reflections) &&
                includes(plan.pass(Stage::Reflections).reads, Product::Lighting) && !plan.composite_reflections,
            "Reflections-only preview needs scene lighting but should not composite reflections twice.");
    options.output = Output::Lighting;
    options.specular_indirect = SpecularIndirect::ScreenSpace;
    options.temporal_antialiasing = true;
    plan = make_frame_plan(options, world);
    require(plan.composite_reflections && plan.output_producer.effective == Provider::TemporalLighting &&
                includes(plan.pass(Stage::Composition).reads, Product::Lighting | Product::Reflections) &&
                includes(plan.pass(Stage::Reconstruction).reads, Product::CompositedRadiance) &&
                plan.pass(Stage::Preview).reads == Product::ReconstructedLighting,
            "Reflections must enter scene-linear composition before temporal reconstruction and display.");
    auto layered = world;
    layered.has_view_layers = true;
    plan = make_frame_plan(options, layered);
    require(plan.executes(Stage::ViewLayers) &&
                includes(plan.pass(Stage::ViewLayers).reads, Product::OpaqueRadiance | Product::CameraDepth | Product::DirectionalShadow),
            "Ordered layers require an immutable opaque source, opaque depth and their own world-space shadow query.");
    verify_dependencies(plan);
    options.output = Output::PathReference;
    plan = make_frame_plan(options, layered);
    require(!plan.executes(Stage::ViewLayers) && !plan.executes(Stage::Composition),
            "Physical path transport must not overlay view-only alpha/refraction a second time.");
}

void verify_ray_availability() {
    FrameOptions options;
    options.technique = Technique::RayTraced;
    options.ray_ambient_occlusion = true;
    options.specular_indirect = SpecularIndirect::RayTraced;
    options.diffuse_indirect = DiffuseIndirect::Probes;
    const FrameAvailability missing{.has_instances = true, .has_local_shadow_views = true};
    auto                    plan = make_frame_plan(options, missing);
    require(plan.available() && plan.effective.technique == Technique::Hard &&
                plan.visibility == ProviderChoice{Provider::RayTracedShadows, Provider::HardShadows, FrameFallback::RaySceneUnavailable},
            "Raster shadows must declare why they were selected for missing ray data.");
    require(plan.occlusion.effective == Provider::ScreenSpaceOcclusion && plan.specular.effective == Provider::EnvironmentSpecular &&
                plan.diffuse.effective == Provider::EnvironmentDiffuse && !plan.effective.uses_probes() && !plan.uses_probes &&
                !plan.executes(Stage::Probes),
            "All unavailable ray consumers must use their effective fallbacks.");
    require(plan.executes(Stage::Shadow) && plan.executes(Stage::LocalShadows),
            "The visibility fallback must produce both raster shadow inputs.");
    options.output = Output::Visibility;
    const FrameAvailability populated{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    plan = make_frame_plan(options, populated);
    require(includes(plan.pass(Stage::Visibility).reads, Product::RayScene | Product::CameraDepth | Product::GeometricNormals) &&
                !plan.executes(Stage::Shadow),
            "Software ray visibility reconstructs positions and offsets rays using the geometric normals.");
    options.output = Output::ProbeDiffuse;
    plan = make_frame_plan(options, missing);
    require(!plan.available() && plan.output_producer.fallback == FrameFallback::RaySceneUnavailable && !plan.executes(Stage::Probes) &&
                plan.executes(Stage::Preview),
            "The isolated probe view must report unavailable rather than presenting an approximation.");
    options.output = Output::PathReference;
    plan = make_frame_plan(options, missing);
    require(!plan.available() && plan.output_producer.requested == Provider::PathIntegration && !plan.executes(Stage::Reference) &&
                plan.pass(Stage::Preview).reads == Product::None,
            "The reference display cannot read stale ray scene data.");
    const FrameAvailability empty{.ray_scene = RaySceneStatus::Empty};
    plan = make_frame_plan(options, empty);
    require(plan.available() && plan.executes(Stage::Reference) && !plan.executes(Stage::Surface) && !plan.executes(Stage::Lighting),
            "The empty ray scene should still trace the environment.");
    plan.set_reference_cached(true);
    require(!plan.executes(Stage::Reference) && includes(plan.published, Product::ReferenceRadiance),
            "A saturated reference must publish the latest accumulated image.");
    plan.set_reference_cached(false);
    require(plan.executes(Stage::Reference) && !includes(plan.published, Product::ReferenceRadiance),
            "An invalidated reference must resume recording samples.");
}

void verify_temporal_inputs() {
    FrameOptions current;
    current.ambient_occlusion = false;
    const auto previous = current;
    current.exposure_ev = 2;
    current.eye_adaptation = true;
    current.light_half_life_s = 0.8F;
    current.reflection_range = 1.F;
    current.ao_radius = 2;
    current.probe_strength = 0.6f;
    require(same_temporal_lighting_inputs(current, previous), "Display edits and disabled providers must keep the accumulated lighting.");
    current.specular_indirect = SpecularIndirect::ScreenSpace;
    require(!same_temporal_lighting_inputs(current, previous), "Enabling composited reflection radiance must invalidate temporal history.");
    current.specular_indirect = SpecularIndirect::Environment;
    current.diffuse_indirect = DiffuseIndirect::Probes;
    require(!same_temporal_lighting_inputs(current, previous), "Changing a diffuse provider must invalidate lighting history.");
}

void verify_reference_override() {
    FrameOptions requested;
    requested.output = Output::PathReference;
    tajs::test::visibility_buffer.apply(requested);
    requested.reference_denoise = true;
    requested.temporal_antialiasing = true;
    requested.fsr_quality = 3;
    requested.frame_generation = true;
    requested.specular_indirect = SpecularIndirect::RayTraced;
    requested.diffuse_indirect = DiffuseIndirect::Probes;
    requested.indirect_ray_budget = 480;
    requested.secondary.entries = 1024;
    requested.reference_samples = 47;
    requested.reference_bounces = 4;
    requested.reference_samples_per_frame = 2;
    FrameAvailability const available{
        .ray_scene = RaySceneStatus::Populated, .has_instances = true, .fsr_available = true, .presentation_inputs = true};
    auto const reference = make_frame_plan(requested, available);
    verify_dependencies(reference);
    expect_reference_plan_invariants(reference);
    EXPECT_FALSE(reference.complex_path_transport);
    EXPECT_EQ(reference.requested.specular_indirect, SpecularIndirect::RayTraced);
    EXPECT_EQ(reference.requested.diffuse_indirect, DiffuseIndirect::Probes);
    EXPECT_FALSE(reference.effective.has_reflections() || reference.effective.uses_probes() || reference.effective.uses_screen_diffuse());
    EXPECT_EQ(reference.effective.indirect_ray_budget, 0U);
    require(reference.requested.reference_denoise && reference.requested.visibility_buffer() && reference.requested.frame_generation &&
                reference.effective.reference_samples == 47 && reference.effective.reference_bounces == 4 &&
                reference.effective.reference_samples_per_frame == 2,
            "Reference must preserve authored choices and its explicit transport budget without silently raising work.");
    auto budget = requested;
    budget.reference_samples = 20000;
    budget.reference_bounces = 64;
    budget.reference_samples_per_frame = 32.F;
    auto const limited = make_frame_plan(budget, available);
    require(limited.requested.reference_samples_per_frame == 32.F && limited.effective.reference_samples_per_frame == 32.F &&
                limited.effective.reference_bounces == 64 && path_sample_limit(limited.effective) == 20000,
            "Bounce depth must not reduce the requested samples per frame.");
    budget.reference_bounces = 8;
    require(make_frame_plan(budget, available).effective.reference_samples_per_frame == 32.F,
            "A shallow path must admit the maximum authored batch rate.");
    budget.reference_samples = std::numeric_limits<unsigned>::max();
    budget.reference_bounces = 0;
    budget.reference_samples_per_frame = std::numeric_limits<float>::quiet_NaN();
    auto const sanitized = make_frame_plan(budget, available);
    require(path_sample_limit(sanitized.effective) == tajs::scene::RenderSettings::max_path_samples &&
                sanitized.effective.reference_bounces == 1 && sanitized.effective.reference_samples_per_frame == 1.F,
            "Direct frame requests must remain bounded before reaching the shader or accumulating sample indices.");
    budget.continuous_reference = true;
    budget.reference_samples = 5;
    budget.reference_samples_per_frame = 0.25F;
    auto const continuous = make_frame_plan(budget, available);
    require(path_sample_limit(continuous.effective) == tajs::scene::RenderSettings::max_path_samples &&
                continuous.effective.reference_samples_per_frame == 1.F,
            "Continuous mode must use at least one full sample and stop before sample counts approach precision or overflow limits.");
    requested.output = Output::Lighting;
    auto const normal = make_frame_plan(requested, available);
    verify_dependencies(normal);
    require(normal.effective.visibility_buffer() && normal.executes(Stage::Upscaling) && !normal.executes(Stage::PresentationInputs) &&
                includes(normal.pass(Stage::Upscaling).writes, Product::UpscaledRadiance | Product::PresentationGuides) &&
                normal.executes(Stage::Lighting),
            "Leaving reference must restore ordinary requested visibility, lighting, reconstruction and presentation choices.");
    auto optical = available;
    optical.has_complex_path_transport = true;
    requested.output = Output::PathReference;
    require(make_frame_plan(requested, optical).complex_path_transport,
            "Optical materials must retain the general path integrator even without explicit medium interfaces.");
    optical.has_complex_path_transport = false;
    optical.has_medium_interfaces = true;
    require(make_frame_plan(requested, optical).complex_path_transport,
            "Explicit scene or camera media must retain the general path integrator.");
}

void verify_primary_modes() {
    FrameOptions options;
    options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    FrameAvailability const present{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_local_shadow_views = true};
    auto                    plan = make_frame_plan(options, present);
    verify_dependencies(plan);
    require(plan.primary.effective == Provider::SoftwarePrimary && plan.shared_surfaces && !plan.executes(Stage::Culling) &&
                includes(plan.pass(Stage::Surface).reads, Product::RayScene) &&
                includes(plan.pass(Stage::Lighting).reads, Product::SurfaceMaterial | Product::RayScene),
            "Software visibility must publish shared primary interactions for deferred lighting without raster camera culling.");
    plan = make_frame_plan(options, {.has_instances = true});
    verify_dependencies(plan);
    require(plan.available() && !plan.effective.software_primary() &&
                plan.primary == ProviderChoice{Provider::SoftwarePrimary, Provider::HardwareRaster, FrameFallback::RaySceneUnavailable},
            "A missing software primary scene must explicitly fall back to available raster visibility.");
    options.path_transport = true;
    tajs::test::visibility_buffer.apply(options);
    plan = make_frame_plan(options, present);
    verify_dependencies(plan);
    require(plan.path_uses_surface() && plan.shared_surfaces && plan.output_producer.effective == Provider::PathIntegration &&
                includes(plan.pass(Stage::Reference).reads,
                         Product::SurfaceMaterial | Product::GeometricNormals | Product::SurfaceNormals | Product::CameraDepth) &&
                !plan.executes(Stage::Lighting) && !plan.executes(Stage::ViewLayers),
            "Raster-assisted path lighting must consume the shared first interaction and never overlay raster lighting afterward.");
    options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    options.reference_denoise = true;
    plan = make_frame_plan(options, present);
    verify_dependencies(plan);
    require(!plan.path_uses_surface() && plan.primary.effective == Provider::SoftwarePrimary && plan.executes(Stage::Denoise) &&
                plan.output_product == Product::DenoisedRadiance,
            "Software path lighting and its display filter require physical primary guides.");
    plan = make_frame_plan(options, {});
    verify_dependencies(plan);
    require(!plan.available() && !plan.executes(Stage::Reference) && !plan.executes(Stage::Denoise),
            "Unavailable physical path transport must not silently substitute composited lighting or stale reconstruction.");
}

void verify_visibility_modes() {
    FrameAvailability const present{.has_instances = true};
    FrameOptions            options;
    options.output = Output::Normals;
    tajs::test::visibility_buffer.apply(options);
    auto plan = make_frame_plan(options, present);
    verify_dependencies(plan);
    require(plan.primary.effective == Provider::HardwareRaster && plan.effective.visibility_buffer() &&
                plan.executes(Stage::DepthPrepass) && !plan.executes(Stage::DepthPyramid) && !plan.executes(Stage::OcclusionCulling) &&
                includes(plan.pass(Stage::Surface).reads, Product::PrimitiveVisibility | Product::CameraDepth) &&
                !frame_needs_ray_scene(options),
            "Visibility decoding must have an explicit coverage producer and must not require ray acceleration geometry.");
    options.gpu_occlusion_culling = true;
    options.capture_occlusion_counts = true;
    options.gpu_frustum_culling = false;
    plan = make_frame_plan(options, present);
    verify_dependencies(plan);
    require(!plan.executes(Stage::Culling) && plan.executes(Stage::DepthPyramid) && plan.executes(Stage::OcclusionCulling) &&
                includes(plan.pass(Stage::Surface).reads, Product::CameraDepth | Product::PrimitiveVisibility) &&
                !includes(plan.pass(Stage::Surface).reads, Product::OcclusionVisibleInstances),
            "Current-depth occlusion must remain independently selectable from the preserved frustum control.");
    options.output = Output::Lighting;
    options.capture_occlusion_counts = false;
    plan = make_frame_plan(options, present);
    verify_dependencies(plan);
    require(plan.output_producer.effective == Provider::SurfaceLighting && plan.primary.effective == Provider::HardwareRaster &&
                plan.effective.visibility_buffer() && !plan.shared_surfaces &&
                includes(plan.pass(Stage::Lighting).reads, Product::RasterScene | Product::PrimitiveVisibility | Product::Visibility) &&
                !includes(plan.pass(Stage::Lighting).reads, Product::OcclusionVisibleInstances) &&
                !includes(plan.pass(Stage::Lighting).reads, Product::SurfaceMaterial),
            "Visibility lighting must decode original winning triangles without wide material guides or compacted triangle replay.");
    plan = make_frame_plan(options, {.has_instances = true, .has_nontriangles = true});
    verify_dependencies(plan);
    require(includes(plan.pass(Stage::Lighting).reads, Product::PrimitiveVisibility | Product::OcclusionVisibleInstances),
            "Mixed visibility lighting must retain compacted native point/line draws after its fullscreen triangle resolve.");
    options.fsr_quality = 1U;
    plan = make_frame_plan(options, present);
    require(plan.output_producer == ProviderChoice{Provider::FsrUpscaling, Provider::SurfaceLighting, FrameFallback::UpscalerUnavailable},
            "Unavailable upscaling must report the actual visibility lighting fallback provider.");
    options.fsr_quality = 0U;
    options.output = Output::Normals;
    tajs::test::visibility_buffer.apply(options);
    plan = make_frame_plan(options, present);
    verify_dependencies(plan);
    require(plan.primary.effective == Provider::HardwareRaster && plan.executes(Stage::DepthPrepass) &&
                includes(plan.pass(Stage::DepthPrepass).writes, Product::PrimitiveVisibility),
            "Raster surfaces consume winning visibility identities.");
    options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    plan = make_frame_plan(options, {.ray_scene = RaySceneStatus::Populated, .has_instances = true});
    verify_dependencies(plan);
    require(plan.effective.software_primary() && !plan.effective.visibility_buffer() && !plan.effective.gpu_occlusion_culling &&
                !plan.executes(Stage::DepthPrepass) && !plan.executes(Stage::DepthPyramid),
            "Software primary rays must not execute or report unrelated camera raster culling work.");
    for (auto output : viewport_outputs) {
        options.output = output;
        for (bool software : {false, true}) {
            (software ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(options);
            for (auto ray : {RaySceneStatus::Unavailable, RaySceneStatus::Empty, RaySceneStatus::Populated}) {
                verify_dependencies(make_frame_plan(options, {.ray_scene = ray, .has_instances = true, .has_view_layers = true}));
            }
        }
    }
    tajs::test::visibility_buffer.apply(options);
    options.output = Output::PathReference;
    plan = make_frame_plan(options, {.ray_scene = RaySceneStatus::Populated, .has_instances = true});
    require(!plan.executes(Stage::DepthPrepass) && !plan.executes(Stage::OcclusionCulling) && !plan.path_uses_surface(),
            "The independent path reference must not quietly replace its primary rays with raster visibility.");
}

void verify_upscaling() {
    FrameOptions options{};
    options.fsr_quality = 2U;
    options.temporal_antialiasing = true;
    FrameAvailability available{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .fsr_available = true};
    auto              plan = make_frame_plan(options, available);
    require(plan.executes(Stage::Upscaling) && !plan.executes(Stage::Reconstruction) && plan.executes(Stage::Composition) &&
                plan.output_product == Product::UpscaledRadiance && plan.output_producer.effective == FrameProvider::FsrUpscaling,
            "FSR must reconstruct composited HDR once, before display conversion.");
    verify_dependencies(plan);
    available.fsr_available = false;
    plan = make_frame_plan(options, available);
    require(!plan.executes(Stage::Upscaling) && plan.executes(Stage::Reconstruction) && plan.effective.fsr_quality == 0U &&
                plan.output_producer.fallback == FrameFallback::UpscalerUnavailable,
            "Unavailable FSR must retain native rendering and report its actual fallback.");
    verify_dependencies(plan);
    available.fsr_available = true;
    available.perspective_camera = false;
    plan = make_frame_plan(options, available);
    require(plan.reconstruction.fallback == FrameFallback::OrthographicUpscaling && !plan.executes(Stage::Upscaling),
            "Orthographic depth must not be silently treated as perspective depth by FSR.");
    options.path_transport = true;
    plan = make_frame_plan(options, available);
    require(plan.reconstruction.fallback == FrameFallback::PathUpscaling && !plan.executes(Stage::Upscaling),
            "Progressive reference accumulation must retain its original sample estimator.");
    verify_dependencies(plan);
    options.path_transport = false;
    options.output = Output::Normals;
    plan = make_frame_plan(options, available);
    require(!plan.executes(Stage::Upscaling) && plan.effective.fsr_quality == 0U,
            "Diagnostic outputs must retain native pixel identities.");
    options.frame_generation = true;
    available.presentation_inputs = true;
    for (auto output : {Output::Normals, Output::PathReference, Output::Lighting}) {
        for (auto primary : tajs::test::primary_cases) {
            for (bool perspective : {false, true}) {
                for (bool path : {false, true}) {
                    options.output = output;
                    primary.apply(options);
                    options.path_transport = path;
                    available.perspective_camera = perspective;
                    plan = make_frame_plan(options, available);
                    auto const reason = output != Output::Lighting ? FrameFallback::NativeOutput
                                        : path                     ? FrameFallback::PathUpscaling
                                        : perspective              ? FrameFallback::None
                                                                   : FrameFallback::OrthographicUpscaling;
                    require(plan.reconstruction.fallback == reason && plan.generation_fallback == reason &&
                                plan.effective.frame_generation == (reason == FrameFallback::None) &&
                                plan.executes(Stage::Upscaling) == (reason == FrameFallback::None),
                            "FSR and generation must expose bypasses for every primary, projection and output.");
                }
            }
        }
    }
}

void verify_combinations() {
    for (unsigned option = 0; option < 32; ++option) {
        for (const auto output : viewport_outputs) {
            FrameOptions options;
            options.output = output;
            options.ambient_occlusion = (option & 1) != 0;
            options.ray_ambient_occlusion = (option & 2) != 0;
            options.specular_indirect = (option & 4) != 0 ? SpecularIndirect::RayTraced : SpecularIndirect::Environment;
            options.temporal_antialiasing = (option & 8) != 0;
            options.diffuse_indirect = (option & 16) != 0 ? DiffuseIndirect::Probes : DiffuseIndirect::Environment;
            for (unsigned technique = 0; technique < techniques.size(); ++technique) {
                options.technique = static_cast<Technique>(technique);
                for (const auto ray_scene : {RaySceneStatus::Unavailable, RaySceneStatus::Empty, RaySceneStatus::Populated}) {
                    const FrameAvailability world{.ray_scene = ray_scene,
                                                  .has_instances = ray_scene != RaySceneStatus::Empty,
                                                  .has_local_shadow_views = true,
                                                  .directional_shadow_cached = option % 2 == 0,
                                                  .local_shadows_cached = option % 3 == 0,
                                                  .probes_cached = option % 5 == 0,
                                                  .reference_cached = option % 7 == 0,
                                                  .has_view_layers = option % 2 != 0};
                    const auto              plan = make_frame_plan(options, world);
                    verify_dependencies(plan);
                    if (ray_scene != RaySceneStatus::Unavailable) {
                        bool reads_ray_scene = false;
                        for (const auto& pass : plan.passes) {
                            reads_ray_scene |= pass.required && includes(pass.reads, Product::RayScene);
                        }
                        require(frame_needs_ray_scene(options) == reads_ray_scene,
                                "Hosts must request the ray scene when any planned producer needs it.");
                    }
                }
            }
        }
    }
}

void verify_nontriangle_primary() {
    FrameAvailability available{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_nontriangles = true};
    {
        FrameOptions options;
        options.output = Output::PathReference;
        tajs::test::visibility_buffer.apply(options);
        auto const plan = make_frame_plan(options, available);
        require(plan.path_uses_surface() && plan.shared_surfaces && !plan.effective.software_primary() &&
                    plan.effective.visibility_buffer() && plan.primary.fallback == FrameFallback::NonTriangleRasterPrimary,
                "Zero-area point/line primitives need explicit raster primary coverage in a path frame.");
        verify_dependencies(plan);
        options.output = Output::Lighting;
        options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
        auto const software = make_frame_plan(options, available);
        require(software.effective.software_primary() && software.shared_surfaces,
                "Software camera visibility can retain its triangle provider while rasterizing point/line primary guides.");
        verify_dependencies(software);
    }
}

void verify_medium_primary() {
    FrameAvailability available{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_medium_interfaces = true};
    {
        FrameOptions options;
        tajs::test::visibility_buffer.apply(options);
        options.path_transport = true;
        auto plan = make_frame_plan(options, available);
        verify_dependencies(plan);
        require(
            plan.available() && !plan.path_uses_surface() && plan.effective.software_primary() && !plan.shared_surfaces &&
                plan.executes(Stage::Reference) && !plan.executes(Stage::Surface) && !plan.executes(Stage::Culling) &&
                !includes(plan.pass(Stage::Reference).reads, Product::SurfaceMaterial) &&
                plan.output_producer == ProviderChoice{Provider::PathIntegration, Provider::PathIntegration, FrameFallback::None} &&
                plan.primary == ProviderChoice{Provider::HardwareRaster, Provider::SoftwarePrimary, FrameFallback::MediumInterfacePrimary},
            "A participating camera medium or explicit interface must trace every camera boundary instead of skipping to a raster hit.");
        options.reference_denoise = true;
        plan = make_frame_plan(options, available);
        verify_dependencies(plan);
        require(plan.primary.effective == Provider::SoftwarePrimary && plan.shared_surfaces && plan.executes(Stage::Denoise) &&
                    includes(plan.pass(Stage::Surface).reads, Product::RayScene) &&
                    !includes(plan.pass(Stage::Reference).reads, Product::SurfaceMaterial),
                "Medium-aware independent path rays may publish separate software primary guides for denoising.");
        plan = make_frame_plan(options, {.has_instances = true, .has_medium_interfaces = true});
        verify_dependencies(plan);
        require(!plan.available() && !plan.executes(Stage::Reference) &&
                    plan.output_producer ==
                        ProviderChoice{Provider::PathIntegration, Provider::Unavailable, FrameFallback::RaySceneUnavailable},
                "Required medium-aware camera rays must not fall back to a physically incomplete raster primary when ray data is absent.");
        options.output = Output::PathReference;
        plan = make_frame_plan(options, available);
        verify_dependencies(plan);
        require(plan.output_producer == ProviderChoice{Provider::PathIntegration, Provider::PathIntegration, FrameFallback::None} &&
                    !plan.path_uses_surface(),
                "An explicitly requested independent path reference already satisfies medium camera tracing without a fallback.");
        auto mixed = available;
        mixed.has_nontriangles = true;
        for (auto output : {Output::PathReference, Output::Lighting}) {
            options.output = output;
            plan = make_frame_plan(options, mixed);
            verify_dependencies(plan);
            require(
                !plan.available() && plan.output_producer.fallback == FrameFallback::NonTriangleMediumTransport &&
                    !plan.executes(Stage::Reference) && !plan.executes(Stage::Denoise) && plan.pass(Stage::Preview).reads == Product::None,
                "Unsupported mixed medium and point/line path transport must report unavailable instead of dropping geometry or boundaries.");
        }
        options.path_transport = false;
        options.reference_denoise = false;
        plan = make_frame_plan(options, mixed);
        verify_dependencies(plan);
        require(plan.available() && plan.executes(Stage::Lighting) && plan.effective.visibility_buffer() &&
                    plan.output_producer.fallback == FrameFallback::None,
                "Participating-media path requirements must not disable ordinary opaque raster or visibility lighting.");
    }
}
} // namespace

TEST(RendererFramePlan, UnknownShadowTechnique) { verify_unknown_shadow_technique(); }

TEST(RendererFramePlan, MinimalViews) { verify_minimal_views(); }

TEST(RendererFramePlan, ShadowCullingFollowsDirtyMaps) {
    FrameOptions frame{.technique = Technique::Filtered, .output = Output::ShadowMap};
    frame.gpu_frustum_culling = false;
    FrameAvailability world{.has_instances = true, .has_local_shadow_views = true, .wave_operations = true};
    auto              plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.executes(Stage::Culling));
    EXPECT_TRUE(plan.effective.gpu_shadow_culling);
    EXPECT_TRUE(plan.effective.wave_culling);
    EXPECT_TRUE(plan.executes(Stage::ShadowCulling));
    EXPECT_TRUE(includes(plan.pass(Stage::Shadow).reads, Product::ShadowDraws));

    world.directional_shadow_cached = true;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.executes(Stage::ShadowCulling));
    EXPECT_FALSE(plan.executes(Stage::Shadow));
    EXPECT_FALSE(plan.effective.gpu_shadow_culling);
    EXPECT_FALSE(plan.effective.wave_culling);

    frame.output = Output::Lighting;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.executes(Stage::ShadowCulling));
    EXPECT_FALSE(plan.executes(Stage::Shadow));
    EXPECT_TRUE(plan.executes(Stage::LocalShadows));

    world.shadow_culling_supported = false;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.requested.gpu_shadow_culling);
    EXPECT_FALSE(plan.effective.gpu_shadow_culling);
    EXPECT_FALSE(plan.effective.wave_culling);
    EXPECT_FALSE(plan.executes(Stage::Shadow));
    EXPECT_TRUE(plan.executes(Stage::LocalShadows));
    EXPECT_FALSE(plan.pass(Stage::ShadowCulling).required);
    EXPECT_FALSE(includes(plan.pass(Stage::LocalShadows).reads, Product::ShadowDraws));

    world.shadow_culling_supported = true;
    frame.technique = Technique::Off;
    plan = make_frame_plan(frame, world);
    EXPECT_FALSE(plan.effective.gpu_shadow_culling);
    EXPECT_FALSE(plan.pass(Stage::ShadowCulling).required);
}

TEST(RendererFramePlan, PackedCommandsKeepSourceOrderAndPrimitiveDomains) {
    std::array batches{CullingBatch{0, 1, 6, 0}, CullingBatch{1, 1, 3, 1}, CullingBatch{2, 1, 9, 2}, CullingBatch{3, 1, 3, 3}};
    for (unsigned i = 0; i < batches.size(); ++i) {
        batches[i].pool = i == 3 ? 9 : 8;
        batches[i].first_index = 30 - i * 9;
        batches[i].base_vertex = static_cast<int>(i) * 12;
    }
    auto const layout = IndirectDrawLayout::prepare(batches, {{0, 1, 6, 0, 0}, {1, 1, 3, 1, 0}, {2, 1, 9, 2, 0}, {3, 1, 3, 3, 0}}, 4, 4);
    ASSERT_EQ(layout.blocks.size(), 2U);
    EXPECT_EQ(batches[0].submission_span, 3U);
    EXPECT_EQ(batches[3].submission_span, 1U);
    std::vector<std::byte> data(layout.view_bytes);
    unsigned               count = 2;
    std::memcpy(data.data() + layout.count_offset(0), &count, sizeof(count));
    std::array<D3D12_DRAW_INDEXED_ARGUMENTS, 2> draws{{{6, 1, 30, 0, 0}, {9, 1, 12, 24, 2}}};
    auto const                                  offset = layout.argument_offset(0, false);
    std::memcpy(data.data() + offset, draws.data(), sizeof(draws));
    EXPECT_EQ(layout.counts(data, false), (std::vector<unsigned>{1, 0, 1, 0}));
    std::swap(draws[0], draws[1]);
    std::memcpy(data.data() + offset, draws.data(), sizeof(draws));
    EXPECT_THROW(static_cast<void>(layout.counts(data, false)), std::runtime_error);
}

TEST(RendererFramePlan, AtlasCountsAllAcceptedUpdatesBeforeDraw) {
    FrameGeometryUpdates frame;
    frame.accept({.action = RayAtlasAction::Repack, .upload_bytes = 300, .overlap_bytes = 800});
    frame.accept({.action = RayAtlasAction::Range, .upload_bytes = 8, .overlap_bytes = 500});
    EXPECT_EQ(frame.publications, 2U);
    EXPECT_EQ(frame.repacks, 1U);
    EXPECT_EQ(frame.upload_bytes, 308U);
    EXPECT_EQ(frame.peak_overlap_bytes, 800U);
}

TEST(RendererFramePlan, SpatialParentsEncloseInstanceMajorRanges) {
    std::vector<CullingBatch>  batches{{.first = 0, .count = 128, .index_count = 6, .command_count = 2}};
    auto                       layout = IndirectDrawLayout::prepare(batches, {{0, 128, 3, 0, 0}, {128, 128, 3, 0, 3}}, 256, 128);
    std::vector<CullingBounds> boxes(256);
    for (unsigned i = 0; i < 256; ++i) {
        auto x = static_cast<float>(i);
        boxes[i] = {{x, -x, 0}, {x + 1, 0, 1}, i % 2};
    }
    layout.append_parents(boxes);
    ASSERT_EQ(boxes.size(), 257U);
    EXPECT_EQ(layout.blocks.front().parent_bounds, 256U);
    EXPECT_EQ(boxes.back().min.y, -255.F);
    EXPECT_EQ(boxes.back().max.x, 256.F);
    EXPECT_EQ(layout.row_count(), 256U);
}

TEST(RendererFramePlan, PackedCommandsSplitAtCapacityAndPreserveLocalClusterBases) {
    constexpr unsigned          size = IndirectDrawLayout::block_rows + 2U;
    std::vector<CullingBatch>   batches;
    std::vector<CullingCommand> commands;
    for (unsigned i = 0; i < size; ++i) {
        batches.push_back({.first = i, .count = 1, .index_count = 3, .first_command = i, .first_index = 3 * i, .pool = 1});
        commands.push_back({i, 1, 3, i, 0});
    }
    batches.push_back({.first = size,
                       .count = 1,
                       .index_count = 12,
                       .first_command = size,
                       .command_count = 2,
                       .first_index = 3 * size,
                       .base_vertex = 230,
                       .pool = 1});
    commands.push_back({size, 1, 6, size, 0});
    commands.push_back({size + 1, 1, 6, size, 6});
    auto const layout = IndirectDrawLayout::prepare(batches, std::move(commands), size + 2U, size + 1U);
    ASSERT_EQ(layout.blocks.size(), 3U);
    EXPECT_EQ(batches.front().submission_span, IndirectDrawLayout::block_rows);
    EXPECT_EQ(batches[IndirectDrawLayout::block_rows].submission_span, 2U);
    std::vector<std::byte> data(layout.camera_bytes);
    auto const             block = batches.back().first_block;
    unsigned               count = 1;
    IdentityDraw           draw{2, {6, 1, 3 * size + 6, 230, size}};
    std::memcpy(data.data() + layout.count_offset(block), &count, sizeof(count));
    std::memcpy(data.data() + layout.argument_offset(block, true), &draw, sizeof(draw));
    // The packed tail starts after the camera's full-width reservation,
    // but its second ordinary indexed draw follows the first by 20 bytes.
    constexpr unsigned first = size - 2U;
    auto const         tail = batches[first].first_block;
    auto const         offset = 2U * layout.blocks.size() * sizeof(unsigned) + first * sizeof(IdentityDraw);
    ASSERT_EQ(layout.argument_offset(tail, true), offset);
    constexpr D3D12_DRAW_INDEXED_ARGUMENTS packed[] = {{3, 1, 3 * first, 0, first}, {3, 1, 3 * (first + 1), 0, first + 1}};
    count = 2;
    std::memcpy(data.data() + layout.count_offset(tail), &count, sizeof(count));
    std::memcpy(data.data() + offset, packed, sizeof(packed));
    auto const counts = layout.counts(data, true);
    EXPECT_EQ(counts.at(first), 1U);
    EXPECT_EQ(counts.at(first + 1), 1U);
    EXPECT_EQ(counts.back(), 1U);
    draw.first_primitive += size;
    std::memcpy(data.data() + layout.argument_offset(block, true), &draw, sizeof(draw));
    EXPECT_THROW(static_cast<void>(layout.counts(data, true)), std::runtime_error);
}

TEST(RendererFramePlan, MergedIndirectDrawsReportVisibleBounds) {
    std::array batches{CullingBatch{0, 4, 3}, CullingBatch{4, 2, 12, 1, 3}};
    auto const layout = IndirectDrawLayout::prepare(batches, {{0, 4, 3, 0, 0}, {4, 2, 3, 4, 0}, {6, 2, 6, 4, 3}, {8, 2, 3, 4, 9}}, 10, 6);
    ASSERT_EQ(layout.row_count(), 10U);
    std::vector<std::byte> data(layout.camera_bytes);
    auto const             emit = [&](unsigned block, auto draw) {
        unsigned const count = 1;
        std::memcpy(data.data() + layout.count_offset(block), &count, sizeof(count));
        std::memcpy(data.data() + layout.argument_offset(block, true), &draw, sizeof(draw));
    };
    // Both blocks reserve room for a primitive base. Only the second draws subranges.
    emit(0, D3D12_DRAW_INDEXED_ARGUMENTS{3, 2, 0, 0, 1}); // Instances 1 and 2.
    emit(1, IdentityDraw{1, {9, 1, 3, 0, 5}});            // Clusters 1 and 2 of instance 5.
    std::vector<std::uint8_t> rows(layout.row_count(), 7U);
    auto const                counts = layout.counts(data, true, rows);
    EXPECT_EQ(counts, (std::vector<unsigned>{2, 0, 1, 1}));
    EXPECT_EQ(counts, layout.counts(data, true));
    EXPECT_EQ(rows, (std::vector<std::uint8_t>{0, 1, 1, 0, 0, 0, 0, 1, 0, 1}));
    rows.pop_back();
    EXPECT_THROW(static_cast<void>(layout.counts(data, true, rows)), std::invalid_argument);
}

TEST(RendererFramePlan, IndependentGeometryDemand) {
    FrameOptions frame;
    frame.technique = Technique::Hard;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = tajs::scene::DiffuseIndirect::Off;
    frame.mesh_page_budget_kib = 4096;
    frame.material_mip_upload_kib = 37;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    auto mapped = frame_publication(frame);
    EXPECT_TRUE(mapped.directional_casters);
    EXPECT_TRUE(mapped.permits_camera_cut());
    EXPECT_FALSE(mapped.requires_rays(Stage::Probes));
    EXPECT_EQ(mapped.mip_upload_kib, 37U);
    // Coverage queries need the pinned mask, not the receiver's full shading
    // chain. Adding a reader that shades arbitrary hits must still pin it.
    frame.technique = Technique::RayTraced;
    auto const shadows = frame_publication(frame);
    EXPECT_TRUE(shadows.requires_rays(Stage::Visibility));
    EXPECT_TRUE(shadows.permits_camera_cut());
    EXPECT_EQ(shadows.mip_upload_kib, 37U);
    FrameAvailability live{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .interactive_materials = true};
    for (bool mask : {false, true}) {
        live.local_shadow_mask_supported = mask;
        auto const plan = make_frame_plan(frame, live);
        EXPECT_TRUE(plan.effective.gpu_geometry);
        EXPECT_EQ(plan.effective.material_mip_upload_kib, 37U);
        EXPECT_TRUE(includes(plan.pass(mask ? Stage::LocalShadowMask : Stage::Lighting).reads, Product::RayScene));
    }
    frame.technique = Technique::Off;
    frame.diffuse_indirect = DiffuseIndirect::Environment;
    frame.ambient_occlusion = frame.ray_ambient_occlusion = true;
    auto const ao = frame_publication(frame);
    EXPECT_TRUE(ao.requires_rays(Stage::Occlusion));
    EXPECT_EQ(ao.mip_upload_kib, 37U);
    frame.ambient_occlusion = frame.ray_ambient_occlusion = false;
    frame.technique = Technique::Hard;
    frame.diffuse_indirect = tajs::scene::DiffuseIndirect::Probes;
    auto probes = frame_publication(frame);
    EXPECT_TRUE(probes.directional_casters);
    EXPECT_TRUE(probes.requires_rays(Stage::Probes));
    EXPECT_TRUE(probes.permits_camera_cut());
    EXPECT_EQ(probes.mip_upload_kib, 0U);
    EXPECT_FALSE(probes.requires_rays(Stage::Reference));
    frame.technique = Technique::Off;
    auto unshadowed = frame_publication(frame);
    EXPECT_FALSE(unshadowed.directional_casters);
    EXPECT_FALSE(unshadowed.local_casters);
    EXPECT_TRUE(unshadowed.requires_rays(Stage::Probes));
    frame.output = Output::PathReference;
    auto reference = frame_publication(frame);
    EXPECT_FALSE(reference.permits_camera_cut());
    EXPECT_TRUE(reference.requires_rays(Stage::Reference));
    EXPECT_FALSE(reference.requires_rays(Stage::Probes));
}

TEST(RendererFramePlan, VisibilityAdmissionFollowsResolvedPrimary) {
    FrameAvailability world{.has_instances = true, .visibility_fits_budget = false};
    auto              frame = geometry_fixture_options(Output::WorldPosition);
    tajs::test::software_primary.apply(frame);
    auto denied = [&] {
        auto plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        EXPECT_FALSE(plan.available());
        EXPECT_EQ(plan.output_producer.fallback, FrameFallback::VisibilityBudget);
        try {
            CaptureRefinement::require_available(plan);
            ADD_FAILURE() << "Capture accepted an unavailable output";
        } catch (std::runtime_error const& error) {
            EXPECT_STREQ(error.what(), "Visibility geometry exceeds the available local memory budget");
        }
        EXPECT_FALSE(plan.executes(Stage::DepthPrepass));
        EXPECT_FALSE(plan.executes(Stage::Reference));
        EXPECT_FALSE(plan.executes(Stage::Surface));
        EXPECT_FALSE(plan.executes(Stage::Lighting));
        EXPECT_FALSE(plan.executes(Stage::Materials));
    };
    denied();
    world.ray_scene = RaySceneStatus::Populated;
    EXPECT_TRUE(make_frame_plan(frame, world).available());
    frame.output = Output::PathReference;
    EXPECT_TRUE(make_frame_plan(frame, world).available());
    world.has_nontriangles = true;
    world.has_view_layers = true;
    denied();
    world.has_nontriangles = false;
    for (auto output : {Output::Depth, Output::SurfaceId, Output::VisibilityRow}) {
        frame = geometry_fixture_options(output);
        EXPECT_TRUE(make_frame_plan(frame, world).available());
    }
}

TEST(RendererFramePlan, GpuDetailDoesNotActivateCpuExperiments) {
    tajs::scene::RenderSettings settings;
    FrameAvailability           world{.has_instances = true};
    auto const                  ordinary = make_frame_plan(frame_options(settings), world);
    EXPECT_FALSE(ordinary.effective.gpu_geometry);
    EXPECT_EQ(ordinary.effective.mesh_page_budget_kib, 0U);
    EXPECT_EQ(ordinary.effective.static_mesh_lod_error_pixels, 0.F);
    settings.gpu_geometry = true;
    settings.gpu_frustum_culling = true;
    auto       requested = frame_options(settings);
    auto const selected = make_frame_plan(requested, world);
    EXPECT_TRUE(selected.effective.gpu_geometry);
    EXPECT_TRUE(selected.effective.mesh_cluster_culling);
    EXPECT_GT(selected.effective.mesh_page_budget_kib, 0U);
    requested.gpu_frustum_culling = false;
    requested.static_mesh_lod_error_pixels = 20.F;
    requested.mesh_page_budget_kib = 1024;
    auto const unavailable = make_frame_plan(requested, world);
    EXPECT_TRUE(unavailable.requested.gpu_geometry);
    EXPECT_FALSE(unavailable.effective.gpu_geometry);
    EXPECT_EQ(unavailable.effective.mesh_page_budget_kib, 0U);
    EXPECT_EQ(unavailable.effective.static_mesh_lod_error_pixels, 0.F);
}

TEST(RendererFramePlan, GeometryHierarchyRequiresPagedRasterVisibility) {
    FrameOptions options;
    options.gpu_geometry = options.mesh_cluster_culling = options.gpu_frustum_culling = true;
    options.mesh_page_budget_kib = 4096;
    options.technique = Technique::Off;
    options.ambient_occlusion = false;
    FrameAvailability world{.has_instances = true};
    ASSERT_TRUE(make_frame_plan(options, world).effective.gpu_geometry);
    world.visibility_addressable = false;
    auto const oversized = make_frame_plan(options, world);
    EXPECT_TRUE(oversized.requested.visibility_buffer());
    EXPECT_FALSE(oversized.executes(Stage::DepthPrepass));
    EXPECT_FALSE(oversized.effective.gpu_geometry);
    EXPECT_EQ(oversized.output_producer.fallback, FrameFallback::VisibilityAddressLimit);
    EXPECT_FALSE(oversized.available());
    EXPECT_TRUE(std::ranges::contains(oversized.fallback_reasons(), FrameFallback::VisibilityAddressLimit));
    world.visibility_addressable = true;
    world.visibility_fits_budget = false;
    EXPECT_EQ(make_frame_plan(options, world).output_producer.fallback, FrameFallback::VisibilityBudget);
    world.visibility_fits_budget = true;
    EXPECT_TRUE(make_frame_plan(options, world).effective.visibility_buffer());
    for (auto flag : {&FrameOptions::mesh_cluster_culling, &FrameOptions::gpu_frustum_culling}) {
        auto disabled = options;
        disabled.*flag = false;
        auto const plan = make_frame_plan(disabled, world);
        EXPECT_TRUE(plan.requested.gpu_geometry);
        EXPECT_FALSE(plan.effective.gpu_geometry);
    }
    options.mesh_page_budget_kib = 0;
    EXPECT_FALSE(make_frame_plan(options, world).effective.gpu_geometry);
    options.mesh_page_budget_kib = 4096;
    options.output = Output::PathReference;
    EXPECT_FALSE(make_frame_plan(options, world).effective.gpu_geometry);
}

TEST(RendererFramePlan, WaveCulling) {
    FrameOptions options;
    options.output = Output::SurfaceId;
    options.mesh_cluster_culling = true;
    FrameAvailability world{.has_instances = true};
    auto              plan = make_frame_plan(options, world);
    EXPECT_TRUE(plan.requested.wave_culling);
    EXPECT_FALSE(plan.effective.wave_culling);
    EXPECT_TRUE(plan.effective.mesh_cluster_culling);
    EXPECT_TRUE(plan.executes(Stage::Culling));

    world.wave_operations = true;
    plan = make_frame_plan(options, world);
    EXPECT_TRUE(plan.effective.wave_culling);
    EXPECT_TRUE(plan.effective.mesh_cluster_culling);
    options.wave_culling = false;
    plan = make_frame_plan(options, world);
    EXPECT_FALSE(plan.effective.wave_culling);
    EXPECT_TRUE(plan.executes(Stage::Culling));

    options.wave_culling = true;
    options.gpu_frustum_culling = false;
    EXPECT_FALSE(make_frame_plan(options, world).effective.wave_culling);
    options.capture_occlusion_counts = true;
    options.gpu_occlusion_culling = true;
    plan = make_frame_plan(options, world);
    EXPECT_FALSE(plan.executes(Stage::Culling));
    EXPECT_TRUE(plan.executes(Stage::OcclusionCulling));
    EXPECT_TRUE(plan.effective.wave_culling);
    world.has_instances = false;
    EXPECT_FALSE(make_frame_plan(options, world).effective.wave_culling);
}

TEST(RendererFramePlan, RayAvailability) { verify_ray_availability(); }

TEST(RendererFramePlan, AmbientVisibilityFollowsEffectiveDiffuse) {
    FrameAvailability const ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    for (bool ray : {false, true}) {
        SCOPED_TRACE(ray);
        auto const   estimator = ray ? Provider::RayTracedOcclusion : Provider::ScreenSpaceOcclusion;
        FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = true, .ray_ambient_occlusion = ray};
        auto const   verify = [&](FrameAvailability availability, bool eligible) {
            auto const plan = make_frame_plan(frame, availability);
            verify_dependencies(plan);
            EXPECT_EQ(plan.effective.ambient_occlusion, eligible);
            EXPECT_EQ(plan.executes(Stage::Occlusion), eligible);
            EXPECT_EQ(includes(plan.pass(Stage::Lighting).reads, Product::Occlusion), eligible);
            EXPECT_EQ(plan.occlusion.requested, estimator);
            if (eligible) {
                EXPECT_EQ(plan.diffuse.effective, Provider::EnvironmentDiffuse);
                EXPECT_EQ(plan.occlusion.effective, ray && availability.ray_scene == RaySceneStatus::Populated
                                                        ? Provider::RayTracedOcclusion
                                                        : Provider::ScreenSpaceOcclusion);
            } else {
                EXPECT_EQ(plan.occlusion.effective, Provider::Unavailable);
                EXPECT_EQ(plan.occlusion.fallback, FrameFallback::IneligibleOcclusion);
                EXPECT_FALSE(plan.effective.ray_ambient_occlusion);
            }
            return plan;
        };
        auto const environment = verify(ready, true);
        EXPECT_EQ(environment.ray_counter_stage(), ray ? Stage::Occlusion : Stage::Count);
        auto glossy = frame;
        glossy.specular_indirect = SpecularIndirect::RayTraced;
        auto const combined = make_frame_plan(glossy, ready);
        ASSERT_TRUE(combined.executes(Stage::Reflections));
        EXPECT_EQ(combined.ray_counter_stage(), Stage::Reflections);
        glossy.output = Output::Occlusion;
        EXPECT_EQ(make_frame_plan(glossy, ready).ray_counter_stage(), ray ? Stage::Occlusion : Stage::Count);
        EXPECT_EQ(frame_needs_ray_scene(frame), ray);
        frame.diffuse_indirect = DiffuseIndirect::Probes;
        auto const probes = verify(ready, false);
        EXPECT_EQ(probes.diffuse.effective, Provider::DiffuseProbes);
        EXPECT_FALSE(same_temporal_lighting_inputs(probes.effective, environment.effective));
        auto invalid = ready;
        invalid.probe_grid_valid = false;
        auto const fallback = verify(invalid, true);
        EXPECT_EQ(fallback.diffuse.fallback, FrameFallback::InvalidProbeGrid);
        EXPECT_TRUE(same_temporal_lighting_inputs(fallback.effective, environment.effective));
        auto const pending = verify({.has_instances = true, .ray_build_pending = true}, true);
        EXPECT_EQ(pending.diffuse.fallback, FrameFallback::RayBuildPending);
        EXPECT_EQ(pending.occlusion.fallback, ray ? FrameFallback::RayBuildPending : FrameFallback::None);

        frame.diffuse_indirect = DiffuseIndirect::ScreenSpace;
        EXPECT_EQ(verify(ready, false).diffuse.effective, Provider::ScreenSpaceDiffuse);
        EXPECT_FALSE(frame_needs_ray_scene(frame));
        frame.diffuse_indirect = DiffuseIndirect::Off;
        EXPECT_EQ(verify(ready, false).diffuse.effective, Provider::DiffuseIndirectOff);
        EXPECT_FALSE(frame_needs_ray_scene(frame));
        frame.path_transport = true;
        EXPECT_TRUE(verify(ready, false).integrates_paths());

        frame.ambient_occlusion = false;
        frame.output = Output::Occlusion;
        auto const diagnostic = make_frame_plan(frame, ready);
        verify_dependencies(diagnostic);
        EXPECT_EQ(diagnostic.output_producer.effective, estimator);
        EXPECT_TRUE(diagnostic.executes(Stage::Occlusion));
        EXPECT_FALSE(diagnostic.executes(Stage::Lighting));
        EXPECT_EQ(frame_needs_ray_scene(frame), ray);
        EXPECT_TRUE(includes(diagnostic.pass(Stage::Occlusion).reads,
                             ray ? Product::RayScene | Product::GeometricNormals : Product::SurfaceNormals));
    }
}

TEST(RendererFramePlan, TemporalInputs) { verify_temporal_inputs(); }

TEST(RendererFramePlan, HostAndBudgetConstraintsPreserveRequests) {
    using namespace tajs;
    scene::RenderSettings settings;
    settings.diffuse_indirect = DiffuseIndirect::Probes;
    settings.indirect_ray_budget = probe_ray_count - 1;
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("ao_enabled").empty());
    for (auto key : {"probe_strength", "probe_spacing_m", "probe_radius_m", "probe_updates_per_frame"}) {
        EXPECT_FALSE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason(key).empty());
    }
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("indirect_ray_budget").empty());
    settings.frame_generation = true;
    auto frame = frame_options(settings);
    frame.presentation_supported = false;
    EXPECT_FALSE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    EXPECT_FALSE(frame_needs_ray_scene(frame));
    auto plan = make_frame_plan(frame, {.presentation_inputs = true});
    verify_dependencies(plan);
    EXPECT_EQ(plan.diffuse.fallback, FrameFallback::InsufficientProbeBudget);
    EXPECT_EQ(plan.diffuse.effective, Provider::EnvironmentDiffuse);
    EXPECT_TRUE(plan.requested.frame_generation);
    EXPECT_FALSE(plan.effective.frame_generation);
    EXPECT_EQ(plan.generation_fallback, FrameFallback::PresentationUnavailable);
    EXPECT_FALSE(plan.executes(Stage::PresentationInputs));
    frame.temporal_antialiasing = true;
    frame.indirect_debug = IndirectDebug::SpecularWeights;
    plan = make_frame_plan(frame, {});
    EXPECT_EQ(plan.reconstruction.requested, Provider::TemporalLighting);
    EXPECT_EQ(plan.reconstruction.fallback, FrameFallback::NativeOutput);
    EXPECT_EQ(plan.output_producer.effective, Provider::IndirectDiagnostic);
    EXPECT_FALSE(plan.executes(Stage::Reconstruction));
    frame.indirect_debug = IndirectDebug::None;
    plan = make_frame_plan(frame, {.perspective_camera = false});
    EXPECT_EQ(plan.reconstruction.effective, Provider::TemporalLighting);
    EXPECT_TRUE(plan.executes(Stage::Reconstruction));
    settings.indirect_work = scene::RenderQuality::Low;
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    EXPECT_TRUE(frame_needs_ray_scene(frame_options(settings)));
}

TEST(RendererFramePlan, SpecularViewsSkipScreenDiffuseWithoutEnablingOcclusion) {
    FrameOptions frame;
    frame.ambient_occlusion = true;
    frame.ray_ambient_occlusion = true;
    frame.specular_indirect = SpecularIndirect::ScreenSpace;
    frame.diffuse_indirect = DiffuseIndirect::ScreenSpace;
    auto denied = make_frame_plan(frame, {.screen_diffuse_supported = false});
    EXPECT_EQ(denied.occlusion.effective, Provider::ScreenSpaceOcclusion);
    for (auto view : {IndirectDebug::SpecularWeights, IndirectDebug::SpecularRadiance}) {
        frame.indirect_debug = view;
        auto const plan = make_frame_plan(frame, {});
        verify_dependencies(plan);
        EXPECT_TRUE(plan.available());
        EXPECT_FALSE(plan.executes(Stage::Occlusion));
        EXPECT_FALSE(includes(plan.pass(Stage::Lighting).writes, Product::ScreenDiffuseInputs));
        EXPECT_TRUE(includes(plan.pass(Stage::Lighting).writes, Product::SpecularResponse));
    }
}

TEST(RendererFramePlan, SpecularSettingsResolveOneProviderAndOneReceiverResponse) {
    using namespace tajs;
    struct Method {
        std::string_view key;
        SpecularIndirect method;
        Provider         provider;
        bool             needs_rays;
    };
    constexpr std::array methods{
        Method{"off", SpecularIndirect::Off, Provider::SpecularIndirectOff, false},
        Method{"environment", SpecularIndirect::Environment, Provider::EnvironmentSpecular, false},
        Method{"screen_space", SpecularIndirect::ScreenSpace, Provider::ScreenSpaceReflections, false},
        Method{"ray_traced", SpecularIndirect::RayTraced, Provider::RayTracedReflections, true},
    };
    scene::RenderSettings settings;
    EXPECT_EQ(settings.specular_indirect, SpecularIndirect::Environment);
    for (auto key : {"reflections_enabled", "reflection_method", "coordinated_specular", "reflection_strength"}) {
        EXPECT_THROW(scene::edit_render_setting(settings, key, std::nullopt), std::invalid_argument);
    }
    for (auto const& mode : methods) {
        SCOPED_TRACE(mode.key);
        settings.specular_indirect_enabled = mode.method != SpecularIndirect::Off;
        if (settings.specular_indirect_enabled)
            scene::edit_render_setting(settings, "specular_indirect", mode.key);
        auto const restored = scene::decode_render_settings(scene::encode_render_settings(settings));
        ASSERT_EQ(restored.requested_specular(), mode.method);
        auto frame = frame_options(restored);
        EXPECT_EQ(frame_needs_ray_scene(frame), mode.needs_rays);
        EXPECT_EQ(tajs::renderer::ProjectRenderPlan(restored).publication.ray_scene, mode.needs_rays);
        FrameAvailability ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
        auto              plan = make_frame_plan(frame, ready);
        verify_dependencies(plan);
        EXPECT_EQ(plan.requested.specular_indirect, mode.method);
        EXPECT_EQ(plan.effective.specular_indirect, mode.method);
        EXPECT_EQ(plan.specular, (ProviderChoice{mode.provider, mode.provider}));
        bool const trace = mode.method != SpecularIndirect::Environment && mode.method != SpecularIndirect::Off;
        EXPECT_EQ(plan.executes(Stage::Reflections), trace);
        EXPECT_EQ(plan.composite_reflections, trace);
        EXPECT_EQ(includes(plan.pass(Stage::Lighting).writes, Product::SpecularResponse), trace);
        EXPECT_EQ(includes(plan.pass(Stage::Composition).reads, Product::SpecularResponse), trace);

        frame.indirect_debug = IndirectDebug::DiffuseWeights;
        plan = make_frame_plan(frame, ready);
        verify_dependencies(plan);
        EXPECT_FALSE(frame_needs_ray_scene(frame));
        EXPECT_FALSE(plan.pass(Stage::Reflections).required);
        EXPECT_FALSE(includes(plan.pass(Stage::Lighting).writes, Product::SpecularResponse));

        frame.indirect_debug = IndirectDebug::SpecularWeights;
        plan = make_frame_plan(frame, ready);
        verify_dependencies(plan);
        if (mode.method == SpecularIndirect::Off) {
            EXPECT_FALSE(plan.available());
            EXPECT_EQ(plan.output_producer.fallback, FrameFallback::IndirectViewUnavailable);
            continue;
        }
        EXPECT_TRUE(plan.available());
        EXPECT_EQ(plan.executes(Stage::Reflections), trace);
        EXPECT_TRUE(includes(plan.pass(Stage::Composition).reads, Product::SpecularResponse));

        if (trace) {
            frame.indirect_debug = IndirectDebug::None;
            ready.specular_response_supported = false;
            plan = make_frame_plan(frame, ready);
            verify_dependencies(plan);
            EXPECT_EQ(plan.specular,
                      (ProviderChoice{mode.provider, Provider::EnvironmentSpecular, FrameFallback::SpecularResponseUnavailable}));
            EXPECT_EQ(plan.effective.specular_indirect, SpecularIndirect::Environment);
            EXPECT_FALSE(plan.pass(Stage::Reflections).required);
            EXPECT_FALSE(plan.pass(Stage::Composition).required);
        }
    }
}

TEST(RendererFramePlan, EveryContributionSubsetHasExactlyOneOwner) {
    using namespace tajs;
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    // Each bit independently enables one optional radiance term. Include both
    // values of the environment input, which must never add another lobe.
    for (unsigned bits = 0; bits < 2048; ++bits) {
        SCOPED_TRACE(bits);
        FrameOptions frame;
        frame.surface_emission = bits & 1;
        frame.direct_diffuse = bits & 2;
        frame.direct_specular = bits & 4;
        frame.diffuse_indirect = (bits & 8) ? DiffuseIndirect::Environment : DiffuseIndirect::Off;
        frame.specular_indirect = (bits & 16) ? SpecularIndirect::Environment : SpecularIndirect::Off;
        frame.transmission = bits & 32;
        frame.participating_media = bits & 64;
        frame.visible_background = bits & 128;
        frame.environment_lighting = bits & 256;
        frame.ambient_occlusion = bits & 512;
        frame.technique = (bits & 1024) ? Technique::Hard : Technique::Off;
        auto const expected = 1U | ((bits & 255U) << 1U);
        for (bool path : {false, true}) {
            frame.path_transport = path;
            auto const plan = make_frame_plan(frame, world);
            ASSERT_TRUE(plan.available());
            verify_dependencies(plan);
            EXPECT_EQ(plan.transport.surface, path ? 0U : expected);
            EXPECT_EQ(plan.transport.paths, path ? expected : 0U);
            EXPECT_EQ(plan.executes(Stage::Reference), path);
            if (path || frame.technique == Technique::Off || (!frame.direct_diffuse && !frame.direct_specular))
                EXPECT_FALSE(plan.executes(Stage::Shadow));
            if (path || !frame.ambient_occlusion || !frame.environment_lighting || frame.diffuse_indirect == DiffuseIndirect::Off)
                EXPECT_FALSE(plan.executes(Stage::Occlusion));
            EXPECT_FALSE(plan.executes(Stage::Reflections));
            EXPECT_FALSE(plan.executes(Stage::Probes));
        }
        frame.output = Output::PathReference;
        auto const raw = make_frame_plan(frame, world);
        verify_dependencies(raw);
        EXPECT_EQ(raw.transport.surface, 0U);
        EXPECT_EQ(raw.transport.paths, 511U);
    }
}

TEST(RendererFramePlan, ContributionsOwnOnlyTheirDependencies) {
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    world.receiver_lists_supported = world.procedural_sky = world.has_local_shadow_views = true;
    FrameOptions frame;
    tajs::test::visibility_buffer.apply(frame);
    frame.light_selection = AnalyticLightSelection::ReceiverClusters;
    frame.technique = Technique::RayTraced;
    frame.ray_ambient_occlusion = true;
    frame.environment_lighting = frame.visible_background = false;
    frame.direct_diffuse = frame.direct_specular = false;
    frame.transmission = false;
    EXPECT_FALSE(frame_needs_ray_scene(frame));
    auto plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.executes(Stage::Lighting));
    for (Stage stage : {Stage::Shadow, Stage::LocalShadows, Stage::Visibility, Stage::ReceiverLights, Stage::Occlusion, Stage::Atmosphere,
                        Stage::Sky, Stage::Reflections, Stage::Composition}) {
        EXPECT_FALSE(plan.pass(stage).required) << static_cast<int>(stage);
    }
    frame.transmission = true;
    EXPECT_FALSE(make_frame_plan(frame, world).pass(Stage::Visibility).required);
    world.has_back_transmission = true;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.executes(Stage::Visibility));
    EXPECT_TRUE(plan.executes(Stage::ReceiverLights));
    frame.technique = Technique::Off;
    frame.visible_background = true;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.executes(Stage::Sky));
    EXPECT_TRUE(plan.executes(Stage::Atmosphere));
    EXPECT_FALSE(includes(plan.pass(Stage::Lighting).reads, Product::SkyRadiance));
    EXPECT_FALSE(plan.executes(Stage::Visibility));
    frame.environment_lighting = true;
    frame.visible_background = false;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.executes(Stage::Sky));
    EXPECT_TRUE(plan.executes(Stage::Occlusion));
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::SkyRadiance));
    frame.specular_indirect = SpecularIndirect::Off;
    frame.diffuse_indirect = DiffuseIndirect::Off;
    frame.transmission = frame.participating_media = false;
    frame.direct_specular = true;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.pass(Stage::Atmosphere).required);
    EXPECT_TRUE(plan.executes(Stage::Lighting));
}

TEST(RendererFramePlan, PathReceiversRequireAnEnabledTransportEvent) {
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    FrameOptions      frame;
    frame.path_transport = frame.mesh_light_sampling = true;
    frame.reference_bounces = 2;
    frame.direct_diffuse = frame.direct_specular = false;
    frame.diffuse_indirect = DiffuseIndirect::Off;
    frame.specular_indirect = SpecularIndirect::Off;
    auto plan = make_frame_plan(frame, world);
    EXPECT_FALSE(plan.analytic_lighting_enabled());
    EXPECT_FALSE(plan.effective.mesh_light_sampling);
    EXPECT_TRUE(std::ranges::contains(plan.fallback_reasons(), FrameFallback::MeshLightNoReceiver));
    world.has_thin_path_transport = true;
    plan = make_frame_plan(frame, world);
    EXPECT_TRUE(plan.analytic_lighting_enabled());
    EXPECT_FALSE(plan.effective.mesh_light_sampling);
    frame.reference_bounces = 3;
    EXPECT_TRUE(make_frame_plan(frame, world).effective.mesh_light_sampling);
    frame.transmission = false;
    EXPECT_FALSE(make_frame_plan(frame, world).effective.mesh_light_sampling);
    frame.output = Output::PathReference;
    EXPECT_TRUE(make_frame_plan(frame, world).effective.mesh_light_sampling);
}

TEST(RendererFramePlan, ScreenSourcesRetainOnlyAdmittedDependencies) {
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    world.receiver_lists_supported = world.has_local_shadow_views = true;
    for (bool reflection : {false, true}) {
        FrameOptions frame;
        tajs::test::visibility_buffer.apply(frame);
        frame.technique = Technique::Hard;
        frame.ambient_occlusion = true;
        frame.light_selection = AnalyticLightSelection::ReceiverClusters;
        frame.transmission = frame.direct_diffuse = frame.direct_specular = false;
        frame.diffuse_indirect = reflection ? DiffuseIndirect::Off : DiffuseIndirect::ScreenSpace;
        frame.specular_indirect = reflection ? SpecularIndirect::ScreenSpace : SpecularIndirect::Off;
        auto check = [&](FrameAvailability available, bool admitted) {
            auto const plan = make_frame_plan(frame, available);
            verify_dependencies(plan);
            EXPECT_FALSE(plan.effective.direct_diffuse || plan.effective.direct_specular || plan.effective.transmission);
            EXPECT_EQ(plan.analytic_lighting_enabled(), admitted);
            EXPECT_EQ(plan.pass(Stage::Shadow).required, admitted && frame.technique != Technique::Off);
            EXPECT_EQ(plan.executes(Stage::ReceiverLights), admitted);
            EXPECT_EQ(includes(plan.pass(Stage::Lighting).writes, Product::ReflectionSource), reflection && admitted);
        };
        check(world, true);
        EXPECT_EQ(make_frame_plan(frame, world).executes(Stage::Occlusion), reflection);
        auto denied = world;
        denied.screen_diffuse_supported = denied.specular_response_supported = false;
        check(denied, false);
        frame.technique = Technique::Off;
        check(world, true);
        frame.transmission = frame.direct_diffuse = frame.direct_specular = true;
        frame.diffuse_indirect = DiffuseIndirect::Environment;
        EXPECT_FALSE(includes(make_frame_plan(frame, world).pass(Stage::Lighting).writes, Product::ReflectionSource));
    }
}

TEST(RendererFramePlan, HiddenEmitterSourceFollowsTheEffectiveTracer) {
    FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    FrameOptions      frame;
    frame.surface_emission = false;
    for (auto specular :
         {SpecularIndirect::Off, SpecularIndirect::Environment, SpecularIndirect::ScreenSpace, SpecularIndirect::RayTraced}) {
        frame.specular_indirect = specular;
        auto const plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        bool const screen = specular == SpecularIndirect::ScreenSpace;
        EXPECT_EQ(includes(plan.pass(Stage::Lighting).writes, Product::ReflectionSource), screen);
        EXPECT_EQ(includes(plan.pass(Stage::Reflections).reads, Product::ReflectionSource), screen);
        EXPECT_FALSE(includes(plan.pass(Stage::Reflections).reads, Product::Lighting));
    }
    frame.specular_indirect = SpecularIndirect::ScreenSpace;
    world.specular_response_supported = false;
    auto const denied = make_frame_plan(frame, world);
    verify_dependencies(denied);
    EXPECT_FALSE(includes(denied.pass(Stage::Lighting).writes, Product::ReflectionSource));
    EXPECT_EQ(denied.specular.fallback, FrameFallback::SpecularResponseUnavailable);
}

TEST(RendererFramePlan, ScreenSpaceDiffuse) {
    using namespace tajs;
    scene::RenderSettings settings;
    EXPECT_TRUE(scene::edit_render_setting(settings, "diffuse_indirect", "screen_space"));
    EXPECT_TRUE(scene::edit_render_setting(settings, "ssil_radius_m", "150 cm"));
    EXPECT_TRUE(scene::edit_render_setting(settings, "ssil_strength", "0.75"));
    EXPECT_THROW(scene::edit_render_setting(settings, "ssil_radius_m", "0"), std::invalid_argument);
    EXPECT_THROW(scene::edit_render_setting(settings, "ssil_strength", "1.1"), std::invalid_argument);
    auto const restored = scene::decode_render_settings(scene::encode_render_settings(settings));
    EXPECT_EQ(restored, settings);
    auto frame = frame_options(restored);
    EXPECT_EQ(frame.ssil_radius, 1.5F);
    EXPECT_EQ(frame.ssil_strength, 0.75F);
    EXPECT_FALSE(frame_needs_ray_scene(frame));

    FrameAvailability world{.has_instances = true};
    auto              plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_EQ(plan.diffuse, (ProviderChoice{Provider::ScreenSpaceDiffuse, Provider::ScreenSpaceDiffuse}));
    EXPECT_TRUE(plan.effective.uses_screen_diffuse());
    EXPECT_FALSE(plan.uses_probes || plan.pass(Stage::Probes).required);
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).writes, Product::Lighting | Product::ScreenDiffuseInputs));
    EXPECT_TRUE(includes(plan.pass(Stage::Composition).reads, Product::Lighting | Product::ScreenDiffuseInputs | Product::CameraDepth |
                                                                  Product::SurfaceNormals | Product::GeometricNormals));
    EXPECT_EQ(plan.output_product, Product::CompositedRadiance);
    frame.ssil_radius = 2.F;
    EXPECT_FALSE(same_temporal_lighting_inputs(plan.effective, frame));
    frame.ssil_radius = plan.effective.ssil_radius;
    frame.ssil_strength = 0.25F;
    EXPECT_FALSE(same_temporal_lighting_inputs(plan.effective, frame));

    frame.specular_indirect = SpecularIndirect::ScreenSpace;
    frame.temporal_antialiasing = true;
    world.has_view_layers = true;
    plan = make_frame_plan(frame, world);
    verify_dependencies(plan);
    EXPECT_TRUE(includes(plan.pass(Stage::Composition).reads, Product::ScreenDiffuseInputs | Product::Reflections));
    EXPECT_TRUE(includes(plan.pass(Stage::ViewLayers).reads, Product::OpaqueRadiance));
    EXPECT_TRUE(includes(plan.pass(Stage::Reconstruction).reads, Product::CompositedRadiance));
    world.ray_scene = RaySceneStatus::Populated;
    frame.path_transport = true;
    for (auto output : viewport_outputs) {
        frame.output = output;
        plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        EXPECT_TRUE(plan.requested.uses_screen_diffuse());
        EXPECT_FALSE(plan.effective.uses_screen_diffuse());
        EXPECT_FALSE(includes(plan.pass(Stage::Lighting).writes, Product::ScreenDiffuseInputs));
        EXPECT_FALSE(includes(plan.pass(Stage::Composition).reads, Product::ScreenDiffuseInputs));
    }
}

TEST(RendererFramePlan, EyeAdaptation) {
    using namespace tajs;
    auto const settings = scene::decode_render_settings(
        R"({"eye_adaptation":true,"light_half_life_s":0.5,"dark_half_life_s":2,"low_light_desaturation":0.8})");
    EXPECT_EQ(scene::decode_render_settings(scene::encode_render_settings(settings)), settings);
    auto frame = frame_options(settings);
    EXPECT_TRUE(frame.eye_adaptation);
    EXPECT_EQ(frame.light_half_life_s, 0.5F);
    EXPECT_EQ(frame.dark_half_life_s, 2.F);
    EXPECT_EQ(frame.low_light_desaturation, 0.8F);
    FrameAvailability const world{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .fsr_available = true};
    frame.fsr_quality = 2;
    for (auto const output : viewport_outputs) {
        frame.output = output;
        auto const plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        EXPECT_EQ(plan.executes(Stage::EyeAdaptation), output == Output::Lighting);
        EXPECT_EQ(includes(plan.pass(Stage::Preview).reads, Product::ExposureState), output == Output::Lighting);
        if (output == Output::Lighting) {
            EXPECT_EQ(plan.pass(Stage::EyeAdaptation).reads, Product::UpscaledRadiance);
        }
    }
}

TEST(RendererFramePlan, TajsBvhPartitionLayoutAndExecutionAreIndependent) {
    using namespace tajs;
    using Layout = scene::RayTraversalMethod;
    auto const authored =
        scene::decode_render_settings(R"({"ray_build_method":"median","ray_instance_builder":"median","ray_traversal":"binary"})");
    EXPECT_EQ(authored.ray_build_method, scene::RayBuildMethod::Median);
    EXPECT_EQ(authored.ray_instance_builder, scene::RayBuildMethod::Median);
    EXPECT_EQ(authored.ray_traversal, Layout::Binary);
    EXPECT_EQ(scene::decode_render_settings(scene::encode_render_settings(authored)), authored);
    auto settings = scene::decode_render_settings(R"({"ray_build_method":"morton","ray_traversal":"compressed8","gpu_binary_bvh":false})");
    settings.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    EXPECT_EQ(scene::decode_render_settings(scene::encode_render_settings(settings)), settings);
    for (bool gpu : {false, true}) {
        settings.gpu_binary_bvh = gpu;
        for (auto layout : {Layout::Binary, Layout::Wide4, Layout::Stackless, Layout::Compressed8}) {
            settings.ray_traversal = layout;
            ProjectRenderPlan const plan(settings);
            EXPECT_EQ(plan.final.effective.ray_build.build, scene::RayBuildMethod::Morton);
            EXPECT_EQ(plan.final.effective.ray_build.gpu_binary, gpu && scene::supports_gpu_build(layout));
            EXPECT_EQ(plan.final.ray_layout_fallback, FrameFallback::None);
        }
        auto published = settings.ray_build();
        published.traversal = Layout::Binary;
        auto const fallback = make_frame_plan(frame_options(settings),
                                              {.ray_scene = RaySceneStatus::Populated, .has_instances = true, .ray_build = published});
        EXPECT_EQ(fallback.ray_layout_fallback, FrameFallback::PublishedRayLayout);
        EXPECT_EQ(fallback.requested.ray_build.traversal, Layout::Compressed8);
        EXPECT_EQ(fallback.effective.ray_build.traversal, Layout::Binary);
    }
}

TEST(RendererFramePlan, RaySettingsAndFallbacksStayConsistentAcrossLightingChoices) {
    using namespace tajs;
    auto settings = scene::decode_render_settings(
        R"({"ray_build_method":"binned_sah","ray_traversal":"wide4","ray_geometry_mode":"split_deformations","async_software_blas":true,"ray_instance_builder":"morton","ray_instance_rebuild_enabled":true,"ray_instance_rebuild_percent":50})");
    EXPECT_EQ(scene::decode_render_settings(scene::encode_render_settings(settings)), settings);
    auto inactive = [&](std::string_view key) { return !tajs::renderer::ProjectRenderPlan(settings).inactive_reason(key).empty(); };
    EXPECT_TRUE(inactive("ray_build_method"));
    EXPECT_TRUE(inactive("ray_traversal"));
    EXPECT_TRUE(inactive("async_software_blas"));
    auto const original = settings.ray_build();
    for (auto primary : test::primary_cases) {
        settings.primary_visibility = primary.primary_visibility;
        for (auto transport : {scene::LightingTransport::Composable, scene::LightingTransport::Path}) {
            settings.lighting_transport = transport;
            for (auto shadow :
                 {scene::ShadowMethod::Hard, scene::ShadowMethod::Filtered, scene::ShadowMethod::RayTraced, scene::ShadowMethod::Off}) {
                settings.shadows_enabled = shadow != scene::ShadowMethod::Off;
                if (settings.shadows_enabled) {
                    settings.shadow_method = scene::shadow_source(shadow);
                    if (settings.shadow_method == scene::ShadowSource::ShadowMaps)
                        settings.shadow_filter = scene::shadow_filter_for(shadow);
                }
                for (bool secondary : {false, true}) {
                    settings.ao_method = secondary ? scene::AmbientOcclusionMethod::RayTraced : scene::AmbientOcclusionMethod::ScreenSpace;
                    auto const frame = frame_options(settings);
                    EXPECT_EQ(frame.ray_build, original);
                    EXPECT_EQ(frame_needs_ray_scene(frame), !inactive("ray_build_method"));
                    EXPECT_EQ(frame_publication(frame).defer_rays, !inactive("async_software_blas"));
                    EXPECT_EQ(inactive("shadow_method"), frame.path_transport || !settings.shadows_enabled);
                    EXPECT_EQ(inactive("path_max_bounces"), !frame.path_transport);
                    for (auto status : {RaySceneStatus::Unavailable, RaySceneStatus::Populated}) {
                        auto const pending = frame_publication(frame).defer_rays && status == RaySceneStatus::Unavailable;
                        auto const plan = make_frame_plan(frame, {.ray_scene = status,
                                                                  .has_instances = true,
                                                                  .ray_geometry_mode = scene::RayGeometryMode::Refit,
                                                                  .ray_build = original,
                                                                  .ray_build_pending = pending});
                        verify_dependencies(plan);
                        EXPECT_EQ(plan.requested.ray_geometry_mode, scene::RayGeometryMode::SplitDeformations);
                        EXPECT_EQ(plan.effective.ray_geometry_mode, scene::RayGeometryMode::Refit);
                        EXPECT_EQ(plan.effective.ray_build.asynchronous, frame_publication(frame).defer_rays);
                        EXPECT_EQ(plan.effective.ray_build.build, scene::RayBuildMethod::BinnedSah);
                        EXPECT_EQ(plan.effective.ray_build.instance_build, scene::RayBuildMethod::Morton);
                        EXPECT_EQ(plan.effective.ray_build.instance_rebuild_ratio(), 1.5F);
                        EXPECT_EQ(plan.effective.ray_build.traversal, scene::RayTraversalMethod::Wide4);
                        if (pending) {
                            EXPECT_TRUE(plan.available());
                            EXPECT_FALSE(includes(plan.published, Product::RayScene));
                            if (secondary) {
                                EXPECT_EQ(plan.occlusion.fallback, FrameFallback::RayBuildPending);
                                EXPECT_EQ(plan.occlusion.effective, Provider::ScreenSpaceOcclusion);
                            }
                            if (traces_shadows(frame.technique)) {
                                EXPECT_EQ(plan.visibility.fallback, FrameFallback::RayBuildPending);
                                EXPECT_TRUE(maps_shadows(plan.effective.technique));
                            }
                        }
                    }
                }
            }
        }
    }
}

TEST(RendererFramePlan, QualityLimitsRespectOverridesAvailabilityAndReference) {
    using namespace tajs;
    auto settings = scene::decode_render_settings(
        R"({"geometry_detail":"low","static_mesh_lod_enabled":true,"mesh_paging_enabled":true,"shadow_updates":"low","indirect_work":"low","shadow_method":"shadow_maps","shadow_filter":"filtered","diffuse_indirect":"probes","ray_traversal":"compressed8","static_mesh_lod_error_pixels":0.25,"mesh_page_budget_kib":70000,"shadow_update_budget":42,"probe_updates_per_frame":96,"path_sample_limit":512,"path_max_bounces":6,"reference_sample_limit":128,"reference_max_bounces":8})");
    EXPECT_EQ(scene::decode_render_settings(scene::encode_render_settings(settings)), settings);
    for (auto key : {"static_mesh_lod_error_pixels", "mesh_page_budget_kib", "shadow_update_budget", "probe_updates_per_frame"}) {
        EXPECT_FALSE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason(key).empty());
    }
    auto const        request = frame_options(settings);
    FrameAvailability ready{
        .ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_local_shadow_views = true, .ray_build = settings.ray_build()};
    auto const plan = make_frame_plan(request, ready);
    verify_dependencies(plan);
    EXPECT_EQ(plan.effective.static_mesh_lod_error_pixels, 4.F);
    EXPECT_EQ(plan.effective.mesh_page_budget_kib, 8192U);
    EXPECT_EQ(plan.effective.shadow_update_budget, 2U);
    EXPECT_TRUE(plan.effective.paged_local_shadows);
    EXPECT_EQ(plan.effective.probe_updates_per_frame, 16U);
    EXPECT_EQ(plan.requested.shadow_update_budget, 42U);
    EXPECT_EQ(plan.requested.probe_updates_per_frame, 96U);
    EXPECT_EQ(plan.effective.ray_build.traversal, scene::RayTraversalMethod::Compressed8);
    EXPECT_EQ(plan.ray_layout_fallback, FrameFallback::None);
    auto const pending = make_frame_plan(
        request, {.has_instances = true, .ray_build = {.traversal = scene::RayTraversalMethod::Binary}, .ray_build_pending = true});
    verify_dependencies(pending);
    EXPECT_EQ(pending.requested.ray_build.traversal, scene::RayTraversalMethod::Compressed8);
    EXPECT_EQ(pending.effective.ray_build.traversal, scene::RayTraversalMethod::Binary);
    EXPECT_EQ(pending.ray_layout_fallback, FrameFallback::PublishedRayLayout);
    EXPECT_EQ(pending.visibility.fallback, FrameFallback::None);
    EXPECT_EQ(pending.diffuse.fallback, FrameFallback::RayBuildPending);
    EXPECT_EQ(pending.effective.shadow_update_budget, 2U);
    EXPECT_EQ(pending.effective.probe_updates_per_frame, 0U);
    EXPECT_EQ(pending.diffuse.effective, Provider::EnvironmentDiffuse);

    auto path = request;
    path.path_transport = true;
    path.reference_denoise = true;
    path.fsr_quality = 2;
    path.frame_generation = true;
    path.direct_light_sampling = scene::DirectLightSampling::ReservoirReuse;
    path.reproject_light_proposals = true;
    auto const interactive = make_frame_plan(path, ready);
    EXPECT_EQ(interactive.reconstruction.fallback, FrameFallback::PathUpscaling);
    EXPECT_EQ(interactive.generation_fallback, FrameFallback::PathUpscaling);
    EXPECT_TRUE(interactive.effective.reproject_light_proposals);
    EXPECT_EQ(interactive.effective.reference_samples, 512U);
    EXPECT_EQ(interactive.effective.reference_bounces, 6U);
    select_frame_output(path, Output::PathReference);
    auto const reference = make_frame_plan(path, ready);
    verify_dependencies(reference);
    EXPECT_EQ(reference.effective.reference_samples, 128U);
    EXPECT_EQ(reference.effective.reference_bounces, 8U);
    EXPECT_FALSE(reference.effective.reference_denoise);
    EXPECT_FALSE(reference.effective.reproject_light_proposals);
    EXPECT_EQ(reference.effective.static_mesh_lod_error_pixels, 0.F);
    EXPECT_EQ(reference.effective.mesh_page_budget_kib, 0U);
    EXPECT_EQ(reference.effective.shadow_update_budget, 0U);
    EXPECT_EQ(reference.effective.probe_updates_per_frame, 0U);
    EXPECT_EQ(reference.effective.fsr_quality, 0U);
    EXPECT_EQ(reference.reconstruction.fallback, FrameFallback::NativeOutput);

    for (auto key : {"geometry_detail", "shadow_updates", "indirect_work"}) {
        EXPECT_TRUE(scene::edit_render_setting(settings, key, std::nullopt));
    }
    auto const custom = make_frame_plan(frame_options(settings), ready);
    EXPECT_EQ(custom.effective.static_mesh_lod_error_pixels, .25F);
    EXPECT_EQ(custom.effective.mesh_page_budget_kib, 70000U);
    EXPECT_EQ(custom.effective.shadow_update_budget, 42U);
    EXPECT_EQ(custom.effective.probe_updates_per_frame, 96U);
    EXPECT_EQ(custom.effective.ray_build.traversal, scene::RayTraversalMethod::Compressed8);
}

TEST(RendererFramePlan, IndirectBudgetDoesNotConsumeUnavailableOrReferenceWork) {
    FrameOptions frame;
    frame.diffuse_indirect = DiffuseIndirect::Probes;
    frame.specular_indirect = SpecularIndirect::RayTraced;
    frame.probe_updates_per_frame = 64;
    frame.indirect_ray_budget = 47;
    FrameAvailability ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    auto              plan = make_frame_plan(frame, ready);
    verify_dependencies(plan);
    EXPECT_EQ(plan.diffuse.requested, Provider::DiffuseProbes);
    EXPECT_EQ(plan.diffuse.effective, Provider::EnvironmentDiffuse);
    EXPECT_EQ(plan.diffuse.fallback, FrameFallback::InsufficientProbeBudget);
    EXPECT_EQ(plan.effective.probe_updates_per_frame, 0U);
    EXPECT_EQ(plan.effective.indirect_ray_budget, 47U);
    EXPECT_EQ(plan.effective.specular_indirect, SpecularIndirect::RayTraced);
    EXPECT_FALSE(plan.executes(Stage::Probes));
    frame.indirect_ray_budget = 480;
    plan = make_frame_plan(frame, ready);
    verify_dependencies(plan);
    EXPECT_EQ(plan.diffuse.effective, Provider::DiffuseProbes);
    EXPECT_EQ(plan.effective.probe_updates_per_frame, 5U);
    EXPECT_TRUE(includes(plan.pass(Stage::Composition).reads, Product::SpecularResponse | Product::GeometricNormals));
    EXPECT_FALSE(includes(plan.pass(Stage::Composition).reads, Product::ProbeAtlas));
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::ProbeAtlas));
    EXPECT_FALSE(plan.executes(Stage::Occlusion));
    ready.ray_scene = RaySceneStatus::Unavailable;
    plan = make_frame_plan(frame, ready);
    verify_dependencies(plan);
    EXPECT_EQ(plan.effective.indirect_ray_budget, 0U);
    EXPECT_EQ(plan.diffuse.effective, Provider::EnvironmentDiffuse);
    EXPECT_EQ(plan.diffuse.fallback, FrameFallback::RaySceneUnavailable);
    EXPECT_EQ(plan.specular.effective, Provider::EnvironmentSpecular);
    ready.ray_scene = RaySceneStatus::Populated;
    ready.screen_diffuse_supported = false;
    ready.specular_response_supported = false;
    plan = make_frame_plan(frame, ready);
    verify_dependencies(plan);
    EXPECT_EQ(plan.diffuse.effective, Provider::DiffuseProbes);
    EXPECT_EQ(plan.diffuse.fallback, FrameFallback::None);
    EXPECT_EQ(plan.specular.fallback, FrameFallback::SpecularResponseUnavailable);
    EXPECT_EQ(plan.effective.probe_updates_per_frame, 10U);
    EXPECT_FALSE(plan.composite_reflections);
    frame.indirect_debug = IndirectDebug::SpecularWeights;
    plan = make_frame_plan(frame, ready);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.available());
    EXPECT_EQ(plan.output_producer.fallback, FrameFallback::IndirectViewUnavailable);
    ready.screen_diffuse_supported = ready.specular_response_supported = true;
    frame.temporal_antialiasing = true;
    frame.fsr_quality = 2U;
    frame.eye_adaptation = true;
    for (auto view :
         {IndirectDebug::SpecularWeights, IndirectDebug::SpecularRadiance, IndirectDebug::DiffuseWeights, IndirectDebug::DiffuseRadiance}) {
        frame.indirect_debug = view;
        plan = make_frame_plan(frame, ready);
        verify_dependencies(plan);
        EXPECT_TRUE(plan.available());
        EXPECT_EQ(plan.output_producer.effective, Provider::IndirectDiagnostic);
        EXPECT_FALSE(plan.effective.temporal_antialiasing);
        EXPECT_FALSE(plan.effective.fsr_quality);
        EXPECT_FALSE(plan.effective.eye_adaptation);
    }
    frame.indirect_debug = IndirectDebug::None;
    frame.output = Output::PathReference;
    plan = make_frame_plan(frame, ready);
    verify_dependencies(plan);
    EXPECT_FALSE(plan.uses_probes);
    EXPECT_FALSE(plan.effective.has_reflections());
    EXPECT_EQ(plan.effective.indirect_ray_budget, 0U);
}

TEST(RendererFramePlan, IndirectAllocationCoversEverySlotAcrossChangingPressure) {
    EXPECT_EQ(probe_allowance(64, 0, true), 64U);
    EXPECT_EQ(probe_allowance(64, 47, true), 0U);
    EXPECT_EQ(probe_allowance(64, 48, true), 1U);
    EXPECT_EQ(probe_allowance(64, 48 * 3, true), 1U);
    EXPECT_EQ(probe_allowance(64, 48 * 3, false), 3U);
    constexpr unsigned           pixels = 101U;
    std::array<unsigned, pixels> visits{};
    unsigned                     cursor = 0;
    for (unsigned frame = 0; frame < 4U; ++frame) {
        IndirectWork work;
        work.probe_queries = frame % 2U == 0 ? 48U : 0U;
        allocate_reflection_slots(work, 60U, pixels, cursor);
        EXPECT_EQ(work.reflection_slots + work.probe_queries, 60U);
        for (auto offset = 0U; offset < work.reflection_slots; ++offset) {
            ++visits[(offset + work.reflection_first) % pixels];
        }
        cursor = next_reflection_slot(work);
    }
    EXPECT_EQ(std::ranges::count(visits, 0U), 0);
    EXPECT_EQ(std::ranges::count(visits, 2U), 43);
    IndirectWork work;
    work.probe_queries = 48U;
    allocate_reflection_slots(work, 48, pixels, cursor);
    EXPECT_EQ(work.reflection_slots, 0U);
    EXPECT_EQ(next_reflection_slot(work), cursor);
    allocate_reflection_slots(work, 0, pixels, cursor);
    EXPECT_EQ(work.reflection_slots, pixels);
    allocate_reflection_slots(work, 48, 0, cursor);
    EXPECT_EQ(next_reflection_slot(work), 0U);
}

TEST(RendererFramePlan, PendingReflectionsAndBindingLimitsKeepAuthoredChoices) {
    using namespace tajs;
    scene::RenderSettings settings;
    settings.specular_indirect = SpecularIndirect::RayTraced;
    settings.split_ray_triangles = true;
    EXPECT_TRUE(settings.gpu_binary_bvh);
    EXPECT_TRUE(frame_options(settings).ray_build.gpu_binary);
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("gpu_binary_bvh").empty());
    settings.ray_traversal = scene::RayTraversalMethod::Binary;
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("gpu_binary_bvh").empty());
    settings.ray_traversal = scene::RayTraversalMethod::Wide4;
    EXPECT_FALSE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("gpu_binary_bvh").empty());
    settings.ray_traversal = scene::RayTraversalMethod::Binary;
    settings.async_software_blas = true;
    settings.terrain_cell_proxies = true;
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("split_ray_triangles").empty());
    FrameAvailability limits{.ray_scene = RaySceneStatus::Unavailable, .has_instances = true, .ray_build_pending = true};
    auto              plan = make_frame_plan(frame_options(settings), limits);
    verify_dependencies(plan);
    ASSERT_TRUE(plan.available());
    EXPECT_TRUE(plan.requested.ray_build.split_triangles);
    EXPECT_FALSE(plan.effective.ray_build.split_triangles);
    EXPECT_EQ(plan.requested.specular_indirect, SpecularIndirect::RayTraced);
    EXPECT_EQ(plan.effective.specular_indirect, SpecularIndirect::Environment);
    EXPECT_EQ(plan.specular.effective, Provider::EnvironmentSpecular);
    EXPECT_EQ(plan.specular.fallback, FrameFallback::RayBuildPending);
    EXPECT_FALSE(plan.composite_reflections);

    settings.specular_indirect = SpecularIndirect::ScreenSpace;
    plan = make_frame_plan(frame_options(settings), limits);
    verify_dependencies(plan);
    EXPECT_EQ(plan.effective.specular_indirect, SpecularIndirect::ScreenSpace);
    EXPECT_EQ(plan.specular.effective, Provider::ScreenSpaceReflections);
    settings.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    settings.lighting_transport = scene::LightingTransport::Path;
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("split_ray_triangles").empty());
    limits.ray_scene = RaySceneStatus::Populated;
    limits.ray_build_pending = false;
    limits.ray_build = settings.ray_build();
    plan = make_frame_plan(frame_options(settings), limits);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.requested.terrain_cell_proxies);
    EXPECT_FALSE(plan.effective.terrain_cell_proxies);
    EXPECT_TRUE(plan.requested.gpu_frustum_culling);
    EXPECT_FALSE(plan.effective.gpu_frustum_culling);
    EXPECT_TRUE(plan.effective.ray_build.split_triangles);
    EXPECT_FALSE(plan.effective.ray_build.asynchronous);
}

TEST(RendererFramePlan, SettingsDescribeStoredButInactiveEffects) {
    using namespace tajs;
    scene::RenderSettings settings;
    auto active = [&](std::string_view key) { return tajs::renderer::ProjectRenderPlan(settings).inactive_reason(key).empty(); };
    EXPECT_FALSE(active("light_half_life_s"));
    EXPECT_FALSE(active("probe_updates_per_frame"));
    EXPECT_FALSE(active("ssil_strength"));
    EXPECT_TRUE(active("specular_indirect"));
    EXPECT_FALSE(active("reflection_range_m"));
    EXPECT_TRUE(active("paged_local_shadows"));
    settings.shadow_updates = scene::RenderQuality::Balanced;
    EXPECT_FALSE(active("paged_local_shadows"));
    settings.shadow_updates = scene::RenderQuality::Custom;
    settings.shadow_update_budget = 1U;
    EXPECT_FALSE(active("paged_local_shadows"));
    settings.shadow_update_budget = 0U;
    settings.ao_enabled = true;
    settings.ao_method = scene::AmbientOcclusionMethod::RayTraced;
    settings.diffuse_indirect = DiffuseIndirect::Environment;
    EXPECT_TRUE(active("ray_traversal"));
    for (auto diffuse : {DiffuseIndirect::Off, DiffuseIndirect::ScreenSpace}) {
        settings.diffuse_indirect_enabled = diffuse != DiffuseIndirect::Off;
        if (settings.diffuse_indirect_enabled)
            settings.diffuse_indirect = diffuse;
        EXPECT_FALSE(active("ray_traversal"));
        EXPECT_FALSE(frame_needs_ray_scene(frame_options(settings)));
    }
    EXPECT_FALSE(active("fsr_quality"));
    settings.eye_adaptation = true;
    settings.diffuse_indirect = DiffuseIndirect::ScreenSpace;
    settings.specular_indirect = SpecularIndirect::RayTraced;
    settings.reconstruction_enabled = true;
    settings.reconstruction_method = scene::ReconstructionMethod::Fsr;
    EXPECT_TRUE(active("light_half_life_s"));
    EXPECT_TRUE(active("ssil_strength"));
    EXPECT_TRUE(active("specular_indirect"));
    EXPECT_TRUE(active("reflection_range_m"));
    EXPECT_TRUE(active("ray_traversal"));
    EXPECT_TRUE(active("fsr_quality"));
    settings.diffuse_indirect = DiffuseIndirect::Probes;
    EXPECT_FALSE(active("ssil_strength"));
    EXPECT_TRUE(active("probe_updates_per_frame"));
    settings.lighting_transport = scene::LightingTransport::Path;
    settings.path_max_bounces = 1;
    EXPECT_FALSE(active("probe_updates_per_frame"));
    EXPECT_FALSE(active("mesh_light_sampling"));
    EXPECT_FALSE(active("fsr_quality"));
    EXPECT_TRUE(active("ray_traversal"));
    EXPECT_TRUE(active("eye_adaptation"));
    settings.path_max_bounces = 2;
    EXPECT_TRUE(active("mesh_light_sampling"));
    settings.lighting_transport = scene::LightingTransport::Composable;
    EXPECT_TRUE(active("probe_updates_per_frame"));
    EXPECT_TRUE(active("fsr_quality"));
}

TEST(RendererFramePlan, ReferenceOverride) { verify_reference_override(); }

TEST(RendererFramePlan, ReceiverListsAndWorldSamplingStayIndependent) {
    FrameOptions frame;
    tajs::test::visibility_buffer.apply(frame);
    frame.light_selection = AnalyticLightSelection::ReceiverClusters;
    FrameAvailability scene{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .receiver_lists_supported = true};
    auto              plan = make_frame_plan(frame, scene);
    verify_dependencies(plan);
    EXPECT_TRUE(plan.executes(Stage::ReceiverLights));
    EXPECT_TRUE(includes(plan.pass(Stage::Lighting).reads, Product::ReceiverLights));
    scene.receiver_lists_supported = false;
    plan = make_frame_plan(frame, scene);
    verify_dependencies(plan);
    EXPECT_EQ(plan.effective.light_selection, AnalyticLightSelection::None);
    EXPECT_FALSE(plan.executes(Stage::ReceiverLights));
    EXPECT_TRUE(plan.executes(Stage::Lighting));
    scene.receiver_lists_supported = true;
    scene.has_nontriangles = true;
    EXPECT_EQ(make_frame_plan(frame, scene).effective.light_selection, AnalyticLightSelection::None);
    scene.has_nontriangles = false;
    frame.path_transport = true;
    for (auto trial : {AnalyticLightSelection::UniformAllHits, AnalyticLightSelection::WorldAllHits}) {
        frame.light_selection = trial;
        frame.output = Output::Lighting;
        plan = make_frame_plan(frame, scene);
        verify_dependencies(plan);
        EXPECT_TRUE(plan.executes(Stage::Reference));
        EXPECT_FALSE(plan.executes(Stage::ReceiverLights));
        EXPECT_EQ(plan.effective.light_selection, trial);
        scene.has_complex_path_transport = true;
        EXPECT_EQ(make_frame_plan(frame, scene).effective.light_selection, AnalyticLightSelection::None);
        scene.has_complex_path_transport = false;
        frame.output = Output::PathReference;
        EXPECT_EQ(make_frame_plan(frame, scene).effective.light_selection, AnalyticLightSelection::None);
    }
}

TEST(RendererFramePlan, SpatialReservoirOnlySamplesOpaqueFinalPaths) {
    using enum tajs::scene::DirectLightSampling;
    FrameOptions frame;
    frame.path_transport = true;
    frame.direct_light_sampling = SpatialReservoir;
    FrameAvailability available{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    for (bool software : {false, true}) {
        frame.primary_visibility = software ? tajs::scene::PrimaryVisibility::SoftwareRay : tajs::scene::PrimaryVisibility::Raster;
        auto const plan = make_frame_plan(frame, available);
        EXPECT_EQ(plan.effective.direct_light_sampling, SpatialReservoir);
        EXPECT_EQ(plan.effective.light_selection, AnalyticLightSelection::WorldAllHits);
        EXPECT_FALSE(plan.effective.path_wavefront);
        EXPECT_EQ(plan.direct_sampling_fallback, FrameFallback::None);
        EXPECT_EQ(plan.path_uses_surface(), !software);
        EXPECT_FALSE(plan.executes(Stage::ReceiverLights));
    }
    auto const expect_fallback = [&] {
        auto const plan = make_frame_plan(frame, available);
        EXPECT_EQ(plan.requested.direct_light_sampling, SpatialReservoir);
        EXPECT_EQ(plan.effective.direct_light_sampling, Exhaustive);
        EXPECT_EQ(plan.effective.light_selection, AnalyticLightSelection::None);
        EXPECT_EQ(plan.direct_sampling_fallback,
                  frame.output == Output::PathReference ? FrameFallback::ReferenceSampling : FrameFallback::SpatialLightsUnsupported);
    };
    for (auto flag : {&FrameAvailability::has_complex_path_transport, &FrameAvailability::has_thin_path_transport,
                      &FrameAvailability::has_medium_interfaces, &FrameAvailability::has_nontriangles}) {
        available.*flag = true;
        expect_fallback();
        available.*flag = false;
    }
    frame.output = Output::PathReference;
    expect_fallback();
    EXPECT_TRUE(make_frame_plan(frame, available).effective.path_wavefront);
    frame.output = Output::Lighting;
    frame.direct_light_sampling = ReservoirReuse;
    EXPECT_FALSE(make_frame_plan(frame, available).effective.path_wavefront);
    frame.direct_light_sampling = SpatialReservoir;
    frame.path_transport = false;
    auto const inactive = make_frame_plan(frame, available);
    EXPECT_EQ(inactive.effective.direct_light_sampling, Exhaustive);
    EXPECT_EQ(inactive.direct_sampling_fallback, FrameFallback::None);
}

TEST(RendererFramePlan, SecondaryHitOptionsAreOptionalAndIsolated) {
    FrameOptions frame;
    frame.secondary = {.entries = 1337U, .measure = true};
    FrameAvailability ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    EXPECT_FALSE(make_frame_plan(frame, ready).effective.secondary.active());
    frame.diffuse_indirect = DiffuseIndirect::Probes;
    auto plan = make_frame_plan(frame, ready);
    EXPECT_EQ(plan.effective.secondary.entries, 1024U);
    EXPECT_TRUE(plan.effective.secondary.measure);
    frame.secondary.entries = 1000000U;
    EXPECT_EQ(make_frame_plan(frame, ready).effective.secondary.entries, 65536U);
    frame.secondary.reduce_normals = true;
    plan = make_frame_plan(frame, ready);
    EXPECT_TRUE(plan.effective.secondary.reduce_normals);
    EXPECT_EQ(plan.effective.secondary.entries, 0U);
    ready.secondary_supported = false;
    plan = make_frame_plan(frame, ready);
    EXPECT_FALSE(plan.effective.secondary.active());
    EXPECT_TRUE(plan.uses_probes);
    ready.secondary_supported = true;
    frame.output = Output::PathReference;
    EXPECT_FALSE(make_frame_plan(frame, ready).effective.secondary.active());
    frame.output = Output::Lighting;
    frame.diffuse_indirect = DiffuseIndirect::Environment;
    frame.specular_indirect = SpecularIndirect::RayTraced;
    plan = make_frame_plan(frame, ready);
    EXPECT_FALSE(plan.effective.secondary.reduce_normals);
    EXPECT_TRUE(plan.effective.secondary.measure);
    EXPECT_EQ(plan.effective.secondary.entries, 65536U);
    ready.ray_scene = RaySceneStatus::Unavailable;
    EXPECT_FALSE(make_frame_plan(frame, ready).effective.secondary.active());
}

TEST(RendererFramePlan, PrimaryModes) { verify_primary_modes(); }

TEST(RendererFramePlan, VisibilityModes) { verify_visibility_modes(); }

TEST(RendererFramePlan, Upscaling) { verify_upscaling(); }

TEST(RendererFramePlan, NontrianglePrimary) { verify_nontriangle_primary(); }

TEST(RendererFramePlan, MediumPrimary) { verify_medium_primary(); }

TEST(RendererFramePlan, Combinations) { verify_combinations(); }

TEST(RendererFramePlan, ConcurrentFallbacksRetainEachCauseOnce) {
    using enum FrameFallback;
    FrameOptions frame;
    frame.technique = Technique::RayTraced;
    frame.diffuse_indirect = DiffuseIndirect::ScreenSpace;
    frame.specular_indirect = SpecularIndirect::RayTraced;
    frame.indirect_ray_budget = 480;
    frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::Enabled;
    tajs::test::visibility_buffer.apply(frame);
    FrameAvailability limits{
        .has_instances = true, .shadow_culling_supported = false, .depth_pyramid_supported = false, .screen_diffuse_supported = false};
    auto const plan = make_frame_plan(frame, limits);
    verify_dependencies(plan);
    EXPECT_EQ(plan.diffuse.effective, Provider::EnvironmentDiffuse);
    EXPECT_EQ(plan.specular.effective, Provider::EnvironmentSpecular);
    EXPECT_FALSE(plan.executes(Stage::DepthPyramid));
    EXPECT_FALSE(plan.executes(Stage::ShadowCulling));
    auto const reasons = plan.fallback_reasons();
    for (auto reason : {RaySceneUnavailable, ScreenDiffuseUnavailable, DepthPyramidUnavailable, DepthPredictionUnsupported,
                        ShadowCullingUnavailable, WaveCullingUnavailable}) {
        EXPECT_EQ(std::ranges::count(reasons, reason), 1);
        EXPECT_FALSE(fallback_label(reason).empty());
    }
    limits.ray_scene = RaySceneStatus::Populated;
    limits.ray_build = frame.ray_build;
    limits.shadow_culling_supported = true;
    limits.depth_pyramid_supported = true;
    limits.screen_diffuse_supported = true;
    limits.wave_operations = true;
    frame.ambient_occlusion = false;
    auto const ready = make_frame_plan(frame, limits);
    EXPECT_TRUE(ready.fallback_reasons().empty());
    EXPECT_EQ(ready.effective.depth_prediction, DepthPrediction::Enabled);
}

TEST(RendererFramePlan, PathConstraintsPreserveRequestedIntegrator) {
    using enum FrameFallback;
    FrameOptions frame;
    frame.output = Output::PathReference;
    frame.mesh_light_sampling = true;
    frame.reference_bounces = 1;
    frame.reference_denoise = true;
    frame.diffuse_indirect = DiffuseIndirect::Probes;
    FrameAvailability scene{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_nontriangles = true};
    auto const        path = make_frame_plan(frame, scene);
    verify_dependencies(path);
    EXPECT_EQ(path.output_producer, (ProviderChoice{Provider::PathIntegration, Provider::PathIntegration, None}));
    EXPECT_EQ(path.primary, (ProviderChoice{Provider::SoftwarePrimary, Provider::HardwareRaster, NonTriangleRasterPrimary}));
    auto const reasons = path.fallback_reasons();
    for (auto reason : {NonTriangleRasterPrimary, PathOwnsLighting, MeshLightBounceLimit, ReferenceDenoiseBypassed})
        EXPECT_EQ(std::ranges::count(reasons, reason), 1);
    EXPECT_FALSE(path.effective.mesh_light_sampling);
    EXPECT_FALSE(path.effective.reference_denoise);
    EXPECT_FALSE(path.executes(Stage::Occlusion));
    frame.output = Output::Normals;
    frame.path_transport = true;
    auto const normals = make_frame_plan(frame, scene);
    EXPECT_TRUE(normals.requested.path_transport);
    EXPECT_FALSE(normals.effective.path_transport);
    EXPECT_FALSE(normals.effective.reference_denoise);
    EXPECT_FALSE(std::ranges::contains(normals.fallback_reasons(), MeshLightBounceLimit));
}

TEST(RendererFramePlan, SoftwarePrimaryExcludesRasterCulling) {
    using enum FrameFallback;
    FrameOptions frame;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    frame.gpu_occlusion_culling = true;
    frame.mesh_cluster_culling = true;
    frame.secondary.measure = true;
    frame.technique = Technique::Off;
    auto const plan = make_frame_plan(frame, {.ray_scene = RaySceneStatus::Populated, .has_instances = true});
    verify_dependencies(plan);
    EXPECT_EQ(plan.primary.effective, Provider::SoftwarePrimary);
    auto const reasons = plan.fallback_reasons();
    for (auto reason : {RasterCullingRequired, MeshClustersUnavailable, SecondaryHitsUnavailable})
        EXPECT_TRUE(std::ranges::contains(reasons, reason));
    EXPECT_FALSE(std::ranges::contains(reasons, WaveCullingUnavailable));
    EXPECT_FALSE(std::ranges::contains(reasons, DepthPyramidUnavailable));
    EXPECT_FALSE(plan.executes(Stage::Culling));
}

TEST(RendererFramePlan, RecordingFollowsCheckedOrderAndOnlyRecordsActivePasses) {
    FrameOptions frame{.output = Output::ShadowMap};
    auto const   plan = make_frame_plan(frame, {.has_instances = true, .directional_shadow_cached = true});
    verify_dependencies(plan);
    FramePassCursor recording(plan);
    EXPECT_THROW((void)recording.next(Stage::Preview), std::logic_error);
    EXPECT_FALSE(recording.next(Stage::Atmosphere));
    EXPECT_THROW((void)recording.next(Stage::Atmosphere), std::logic_error);
    EXPECT_THROW((void)recording.next(Stage::Count), std::logic_error);
    for (unsigned index = 1; index < stages.size(); ++index) {
        auto const stage = static_cast<Stage>(index);
        EXPECT_EQ(recording.next(stage), stage == Stage::Preview);
    }
    EXPECT_FALSE(recording.next(Stage::Count));
    EXPECT_THROW((void)recording.next(Stage::Count), std::logic_error);
}

TEST(RendererFramePlan, RetentionRequiresCurrentOwnerValidity) {
    FrameAvailability ready{.ray_scene = RaySceneStatus::Populated,
                            .has_instances = true,
                            .has_local_shadow_views = true,
                            .directional_shadow_cached = true,
                            .local_shadows_cached = true,
                            .probes_cached = true,
                            .procedural_sky = true,
                            .atmosphere_cached = true};
    FrameOptions      frame;
    frame.diffuse_indirect = DiffuseIndirect::Probes;
    auto const cached = make_frame_plan(frame, ready);
    verify_dependencies(cached);
    ASSERT_TRUE(
        includes(cached.published, Product::DirectionalShadow | Product::LocalShadows | Product::ProbeAtlas | Product::SkyRadiance));
    for (auto valid :
         {&FrameAvailability::directional_shadow_cached, &FrameAvailability::local_shadows_cached, &FrameAvailability::probes_cached,
          &FrameAvailability::probe_grid_valid, &FrameAvailability::probe_atlas_supported, &FrameAvailability::atmosphere_cached}) {
        auto stale = cached;
        stale.availability.*valid = false;
        EXPECT_THROW((void)stale.checked_writes(), std::logic_error);
    }
    auto wrong_owner = cached;
    std::swap(wrong_owner.passes[static_cast<unsigned>(Stage::Shadow)], wrong_owner.passes[static_cast<unsigned>(Stage::LocalShadows)]);
    EXPECT_THROW((void)wrong_owner.checked_writes(), std::logic_error);
    auto revoked = cached;
    revoked.availability.ray_scene = RaySceneStatus::Unavailable;
    EXPECT_THROW((void)revoked.checked_writes(), std::logic_error);
}

TEST(RendererFramePlan, SaturatedReferenceDropsSkyWorkUntilSamplingResumes) {
    FrameOptions frame{.output = Output::PathReference};
    for (bool cached_sky : {true, false}) {
        FrameAvailability ready{
            .ray_scene = RaySceneStatus::Populated, .reference_cached = true, .procedural_sky = true, .atmosphere_cached = cached_sky};
        auto plan = make_frame_plan(frame, ready);
        verify_dependencies(plan);
        EXPECT_FALSE(plan.pass(Stage::Atmosphere).required);
        EXPECT_FALSE(includes(plan.published, Product::SkyRadiance));
        plan.set_reference_cached(false);
        verify_dependencies(plan);
        EXPECT_TRUE(plan.pass(Stage::Atmosphere).required);
        EXPECT_EQ(plan.executes(Stage::Atmosphere), !cached_sky);
        EXPECT_EQ(includes(plan.published, Product::SkyRadiance), cached_sky);
        plan.set_reference_cached(true);
        verify_dependencies(plan);
        EXPECT_FALSE(plan.pass(Stage::Atmosphere).required);
        EXPECT_FALSE(includes(plan.published, Product::SkyRadiance));
        plan.availability.reference_cached = false;
        EXPECT_THROW((void)plan.checked_writes(), std::logic_error);
    }
}

TEST(RendererFramePlan, PublicationFollowsTheRequestedProducersBeforeAdmission) {
    using namespace tajs;
    scene::RenderSettings settings;
    settings.specular_indirect = SpecularIndirect::RayTraced;
    settings.mip_streaming_enabled = true;
    settings.gpu_particle_instances = true;
    settings.async_software_blas = true;
    auto const original = settings;
    auto       request = frame_options(settings);
    auto pending = make_frame_plan(request, {.ray_build = settings.ray_build(), .ray_build_pending = true, .interactive_materials = true});
    EXPECT_EQ(pending.specular.fallback, FrameFallback::RayBuildPending);
    EXPECT_EQ(pending.effective.specular_indirect, SpecularIndirect::Environment);
    EXPECT_EQ(pending.effective.material_mip_upload_kib, 0U);
    EXPECT_EQ(pending.full_material_reader, Stage::Reflections);
    EXPECT_TRUE(frame_publication(request).defer_rays);
    EXPECT_FALSE(render_extraction(settings).compact_particles);

    // Admission may withdraw the whole output after texture publication.
    // A preview-only graph must not report projected shading detail.
    auto const denied = make_frame_plan(
        request,
        {.ray_scene = RaySceneStatus::Populated, .has_instances = true, .visibility_fits_budget = false, .interactive_materials = true});
    ASSERT_FALSE(denied.available());
    EXPECT_EQ(denied.output_producer.fallback, FrameFallback::VisibilityBudget);
    EXPECT_FALSE(denied.pass(Stage::Reflections).required);
    EXPECT_EQ(denied.effective.material_mip_upload_kib, 0U);
    EXPECT_EQ(denied.full_material_reader, Stage::Reflections);

    request.indirect_debug = IndirectDebug::DiffuseWeights;
    EXPECT_FALSE(frame_publication(request).ray_scene);
    EXPECT_FALSE(frame_publication(request).defer_rays);
    request.indirect_debug = IndirectDebug::SpecularWeights;
    EXPECT_TRUE(frame_publication(request).ray_scene);
    EXPECT_FALSE(frame_publication(request).defer_rays);
    request.output = Output::ShadowMap;
    request.indirect_debug = IndirectDebug::None;
    request.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    EXPECT_FALSE(frame_publication(request).ray_scene);
    auto const shadows = make_frame_plan(request, {});
    EXPECT_EQ(shadows.primary.requested, Provider::Unavailable);
    EXPECT_EQ(shadows.primary.fallback, FrameFallback::None);
    EXPECT_EQ(request.intent, original);
    EXPECT_EQ(settings, original);

    settings.specular_indirect_enabled = false;
    settings.material_gpu_budget_mib = 320;
    settings.material_cpu_budget_mib = 96;
    auto const project = ProjectRenderPlan(settings);
    EXPECT_EQ(project.final.effective.material_gpu_budget_mib, 320U);
    EXPECT_EQ(project.final.effective.material_cpu_budget_mib, 96U);
    EXPECT_TRUE(render_extraction(settings).compact_particles);
    EXPECT_FALSE(project.publication.ray_scene);
    EXPECT_EQ(project.publication.mip_upload_kib, settings.material_mip_upload_kib);
    EXPECT_EQ(project.final.effective.material_mip_upload_kib, settings.material_mip_upload_kib);
    EXPECT_FALSE(project.inactive_reason("ray_build_method").empty());
    settings.shadow_method = scene::ShadowSource::RayTraced;
    settings.shadows_enabled = true;
    auto const shadow_project = ProjectRenderPlan(settings);
    EXPECT_TRUE(shadow_project.publication.ray_scene);
    EXPECT_TRUE(shadow_project.inactive_reason("mip_streaming_enabled").empty());
    EXPECT_TRUE(shadow_project.inactive_reason("material_mip_upload_kib").empty());
    EXPECT_EQ(shadow_project.final.effective.material_mip_upload_kib, settings.material_mip_upload_kib);
    EXPECT_FALSE(shadow_project.final.full_material_reader);
    auto const shadow_pending =
        make_frame_plan(frame_options(settings), {.has_instances = true, .ray_build_pending = true, .interactive_materials = true});
    EXPECT_EQ(shadow_pending.visibility.effective, FrameProvider::HardShadows);
    EXPECT_EQ(shadow_pending.visibility.fallback, FrameFallback::RayBuildPending);
    EXPECT_EQ(shadow_pending.effective.material_mip_upload_kib, settings.material_mip_upload_kib);
    EXPECT_FALSE(shadow_pending.full_material_reader);
    settings.specular_indirect_enabled = true;
    EXPECT_FALSE(ProjectRenderPlan(settings).inactive_reason("mip_streaming_enabled").empty());
}

TEST(RendererFramePlan, ShadowMapsConsumeWinningTriangle) {
    FrameOptions frame;
    tajs::test::visibility_buffer.apply(frame);
    frame.gpu_occlusion_culling = true;
    frame.ambient_occlusion = false;
    FrameAvailability world{.has_instances = true};
    for (auto method : {Technique::Hard, Technique::Filtered, Technique::ContactHardening}) {
        frame.technique = method;
        auto const plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        EXPECT_TRUE(plan.executes(Stage::Visibility));
        EXPECT_TRUE(includes(plan.pass(Stage::Visibility).reads, Product::PrimitiveVisibility | Product::DirectionalShadow));
        EXPECT_FALSE(includes(plan.pass(Stage::Visibility).reads, Product::VisibleInstances));
        EXPECT_FALSE(plan.executes(Stage::DepthPyramid));
        EXPECT_FALSE(plan.executes(Stage::OcclusionCulling));
        EXPECT_TRUE(plan.requested.gpu_occlusion_culling);
        EXPECT_FALSE(plan.effective.gpu_occlusion_culling);
        EXPECT_FALSE(std::ranges::contains(plan.fallback_reasons(), FrameFallback::DepthPyramidUnavailable));
    }
    world.has_nontriangles = true;
    auto const mixed = make_frame_plan(frame, world);
    verify_dependencies(mixed);
    EXPECT_TRUE(mixed.executes(Stage::OcclusionCulling));
    EXPECT_TRUE(includes(mixed.pass(Stage::Visibility).reads, Product::PrimitiveVisibility | Product::OcclusionVisibleInstances));

    // A prepared source is optional. Only a linked receiver makes the
    // map resolve a consumer of the published ray scene.
    frame.mesh_page_budget_kib = 2048U;
    EXPECT_FALSE(frame_publication(frame).ray_scene);
    world.has_local_shadow_views = true;
    auto const reads_source = [&] {
        auto const plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        EXPECT_FALSE(std::ranges::contains(plan.fallback_reasons(), FrameFallback::NonTriangleRayCoverage));
        EXPECT_EQ(includes(plan.pass(Stage::Lighting).reads, Product::RayScene),
                  includes(plan.pass(Stage::Visibility).reads, Product::RayScene));
        return includes(plan.pass(Stage::Visibility).reads, Product::RayScene);
    };
    world.ray_scene = RaySceneStatus::Populated;
    EXPECT_FALSE(reads_source());
    world.has_receiver_sources = true;
    EXPECT_TRUE(reads_source());
    world.ray_scene = RaySceneStatus::Empty;
    EXPECT_FALSE(reads_source());
    world.ray_scene = RaySceneStatus::Unavailable;
    EXPECT_FALSE(reads_source());

    // Neither software-primary material lookup nor an inline local
    // shadow ray is the optional source lookup. Keep both limitations.
    world.has_shadow_casting_sun = false;
    world.ray_scene = RaySceneStatus::Populated;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    auto const primary = make_frame_plan(frame, world);
    verify_dependencies(primary);
    EXPECT_TRUE(primary.effective.software_primary());
    EXPECT_TRUE(includes(primary.pass(Stage::Lighting).reads, Product::LocalShadows | Product::RayScene));
    EXPECT_TRUE(std::ranges::contains(primary.fallback_reasons(), FrameFallback::NonTriangleRayCoverage));
    tajs::test::visibility_buffer.apply(frame);
    frame.technique = Technique::RayTraced;
    auto const local = make_frame_plan(frame, world);
    verify_dependencies(local);
    EXPECT_TRUE(local.inline_local_shadows());
    EXPECT_TRUE(std::ranges::contains(local.fallback_reasons(), FrameFallback::NonTriangleRayCoverage));

    // Split lighting has no other use for the winning identity. A dedicated
    // local blocker mask owns the projection for a traced light.
    world.has_nontriangles = false;
    frame.split_material_resolve = true;
    world.local_shadow_mask_supported = true;
    for (bool traced : {false, true}) {
        frame.technique = traced ? Technique::RayTraced : Technique::Filtered;
        EXPECT_EQ(frame_publication(frame).ray_scene, traced);
        auto const plan = make_frame_plan(frame, world);
        verify_dependencies(plan);
        EXPECT_FALSE(plan.executes(Stage::Visibility));
        ASSERT_TRUE(plan.effective.split_material_resolve);
        EXPECT_EQ(plan.executes(Stage::LocalShadowMask), traced);
        EXPECT_EQ(includes(plan.pass(Stage::Lighting).reads, Product::PrimitiveVisibility), !traced);
        EXPECT_EQ(includes(plan.pass(Stage::Lighting).reads, Product::RayScene), !traced);
    }
}
