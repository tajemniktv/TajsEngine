#include "tests/support/primary_cases.h"
#include "engine/scene/authoring.h"
#include "engine/graphics/resources/resource.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/indirect/diffuse_probes.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/shadows/local_shadow_maps.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace tajs;

using tajs::test::require;

double linear_sum(const platform::LinearImage& image) {
    double sum = 0;
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        for (unsigned channel = 0; channel < 3; ++channel) {
            const auto value = image.pixels[i + channel];
            require(std::isfinite(value) && value >= 0, "Lighting should stay finite and nonnegative.");
            sum += value;
        }
    }
    return sum;
}

void check_probe_grid_validation(graphics::Device& device) {
    using namespace renderer::frame_layout;
    graphics::DescriptorHeap rtvs(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, probe_rtv + 1);
    graphics::DescriptorHeap srvs(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, probe_updates_srv + 1);
    renderer::DiffuseProbes  probes(device, rtvs, srvs);
    DirectX::XMFLOAT3 const  camera{};
    require(probes.admit_atlas() && probes.prepare(camera, 1.0F, 10.0F, 512U) &&
                probes.dimensions() == std::array<std::uint32_t, 3>{8, 8, 8} && probes.pending_count() == 512U &&
                probes.origin_spacing().x == -3.5F,
            "The camera neighborhood must retain the requested spacing and schedule its cells.");
    probes.finish_update();

    auto const require_invalid = [&](DirectX::XMFLOAT3 const position, float const spacing, float const radius) {
        require(!probes.prepare(position, spacing, radius), "Invalid probe grids must be rejected before GPU allocation.");
    };
    constexpr auto huge = std::numeric_limits<float>::max();
    require_invalid(camera, 0.0F, 10.0F);
    require_invalid(camera, std::numeric_limits<float>::quiet_NaN(), 10.0F);
    require_invalid(camera, 1.0F, std::numeric_limits<float>::infinity());
    require_invalid({huge, 0, 0}, 1.0F, 10.0F);
    require_invalid({-huge, 0, 0}, huge, 10.0F);
    require_invalid({huge, 0, 0}, huge, 10.0F);
    require(!probes.needs_update() && probes.pending_count() == 0U && probes.dimensions() == std::array<std::uint32_t, 3>{8, 8, 8} &&
                probes.origin_spacing().w == 1.0F && probes.radius() == 10.0F,
            "Rejected updates must leave the cached probe grid usable.");
}

void check_probe_grid_fallback(renderer::Renderer& viewer, const scene::RenderWorldSnapshot& world, const scene::RenderSettings& settings) {
    using namespace renderer;
    auto frame = frame_options(settings);
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    frame.technique = Technique::RayTraced;
    frame.probe_spacing = std::numeric_limits<float>::quiet_NaN();
    test::publish(viewer, world, true);
    viewer.draw(world.camera, frame);
    const auto& lighting = viewer.frame_plan();
    require(lighting.available() && lighting.executes(Stage::Lighting) && !lighting.executes(Stage::Probes) &&
                lighting.visibility.effective == FrameProvider::RayTracedShadows &&
                lighting.diffuse ==
                    ProviderChoice{FrameProvider::DiffuseProbes, FrameProvider::EnvironmentDiffuse, FrameFallback::InvalidProbeGrid},
            "Invalid probe settings must fall back to environment diffuse without disabling ray shadows.");

    frame.output = Output::ProbeDiffuse;
    viewer.draw(world.camera, frame);
    const auto& diagnostic = viewer.frame_plan();
    require(!diagnostic.available() && diagnostic.executes(Stage::Preview) && !diagnostic.executes(Stage::Probes) &&
                diagnostic.output_producer.fallback == FrameFallback::InvalidProbeGrid,
            "The standalone probe view must present an unavailable preview for invalid grids.");

    frame.probe_spacing = 1.25f;
    viewer.draw(world.camera, frame);
    const auto& recovered = viewer.frame_plan();
    require(recovered.available() && recovered.executes(Stage::Probes),
            "A valid probe frame must succeed on the same device after an invalid one.");
}

void check_local_shadow_budget(graphics::Device& device) {
    std::vector<renderer::AnalyticLight> lights(7);
    for (auto& light : lights) {
        light.range = 10;
        light.kind = 1;
        light.shadows = 1;
    }
    auto& spot = lights.back();
    spot.kind = 2;
    spot.direction = {0, 0, 1};
    spot.outer_cosine = 0.8f;

    const auto reduced_plan = renderer::plan_local_shadow_matrices(lights, 32);
    require(reduced_plan.size() == 31 && lights[5].shadow_slice == renderer::no_local_shadow_slice && spot.shadow_slice == 30,
            "A full point cube must fit contiguously, and a later spot may fit in the remaining budget.");

    auto grown = renderer::plan_local_shadow_matrices(lights, 37);
    require(grown.size() == 37 && lights[5].shadow_slice == 30 && spot.shadow_slice == 36,
            "Larger budgets should admit local shadow views past the old layer 32 ceiling.");
    renderer::LocalShadowMaps atlas(device, std::move(grown));
    require(atlas.layers() == 0 && atlas.matrices().size() == 37, "Publishing lights alone must not allocate shadow maps.");
    atlas.prepare();
    require(atlas.layers() == 37 && atlas.resource().GetDesc().DepthOrArraySize == atlas.layers(),
            "The shadow resource must be sized to the published layers.");
    auto& list = device.begin();
    atlas.begin_depth(list);
    list.ClearDepthStencilView(atlas.dsv(36), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    atlas.end_depth(list);
    device.submit();

    atlas.publish({});
    require(atlas.layers() == 0 && atlas.matrices().empty(),
            "Removing all shadow lights must release the large atlas and leave a valid empty view.");
    spot.range = 0;
    spot.outer_cosine = -4.37114e-8F; // Float cosine of the valid 90-degree half cone.
    std::span wide_spot(&spot, 1);
    require(renderer::plan_local_shadow_matrices(wide_spot, 5).empty(),
            "A hemispherical spot must reserve a complete cube instead of an invalid near-180-degree frustum.");
    auto const hemisphere = renderer::plan_local_shadow_matrices(wide_spot, 6);
    require(hemisphere.size() == 6 && spot.shadow_slice == 0,
            "The full six-face shadow projection must support an unbounded hemispherical spotlight.");

    std::array directionals{
        renderer::AnalyticLight{.direction = {0, 1, 0}, .radiance = {1, 0, 0}, .shadows = 1U},
        renderer::AnalyticLight{.direction = {1, 1, 0}, .radiance = {0, 0, 1}, .shadows = 1U},
    };
    scene::Bounds const bounds{.min = {-1, -1, -1}, .max = {1, 1, 1}};
    auto const          directional_plan = renderer::plan_local_shadow_matrices(directionals, 1, &bounds);
    require(directional_plan.size() == 1 && directionals.front().shadow_slice == 0 &&
                directionals.back().shadow_slice == renderer::no_local_shadow_slice && directionals.back().radiance.z == 1 &&
                directionals.back().shadows == 1U,
            "An overflow directional loses only its raster map and retains radiance and ray shadows.");
}

void check_nonblocking_submissions(graphics::Device& device) {
    graphics::CommandQueue              queue(device.native());
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "Create test fence");
    graphics::check(queue.native().Wait(gate.Get(), 1), "Hold test GPU submissions");
    std::promise<void> queued;
    auto               completion = queued.get_future();
    std::jthread       submitter([&] {
        try {
            for (unsigned i = 0; i < graphics::CommandQueue::slot_count; ++i) {
                queue.begin();
                queue.execute();
                queue.retire(false);
            }
            queued.set_value();
        } catch (...) {
            queued.set_exception(std::current_exception());
        }
    });
    const auto         status = completion.wait_for(std::chrono::seconds(3));
    graphics::check(gate->Signal(1), "Release test GPU submissions");
    submitter.join();
    queue.wait_idle();
    device.wait_idle();
    completion.get();
    require(status == std::future_status::ready, "All free ring slots should submit while the GPU is gated.");
}

void check_submission_ring(renderer::Renderer& viewer, scene::RenderWorldSnapshot document, const scene::RenderSettings& settings) {
    constexpr unsigned width = 64;
    constexpr unsigned height = 48;
    auto               frame = renderer::frame_options(settings);
    renderer::select_frame_output(frame, renderer::Output::PathReference);
    frame.reference_bounces = 2;
    frame.reference_samples = graphics::CommandQueue::slot_count + 2;
    const auto capture = [&] { return viewer.capture_linear(renderer::Output::PathReference); };
    const auto sequence = [&](renderer::FrameExecution execution) {
        for (unsigned index = 0; index < frame.reference_samples; ++index) {
            viewer.draw(document.camera, frame, execution);
        }
        require(viewer.path_samples() == frame.reference_samples, "Each submitted reference frame must add one sample.");
        return capture();
    };

    test::publish(viewer, document, true);
    viewer.resize(width, height);
    const auto serial = sequence(renderer::FrameExecution::Wait);
    viewer.resize(width + 1, height);
    viewer.resize(width, height);
    const auto queued = sequence(renderer::FrameExecution::Queued);
    require(queued.pixels == serial.pixels, "In-flight draws must preserve constants and reference history across slot reuse.");

    viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
    for (auto& light : document.lights) {
        light.properties.intensity = 0;
    }
    test::publish(viewer, document, true);
    require(viewer.path_samples() == 0, "Publishing over in-flight frames should reset reference accumulation.");
    viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
    viewer.resize(width / 2, height / 2);
    viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
    const auto republished = capture();
    require(republished.width == width / 2 && republished.height == height / 2 && viewer.path_samples() == 1 &&
                linear_sum(republished) < linear_sum(queued) / 4,
            "Scene publication and resize must safely retire queued work and capture the new frame.");
}

void check_placement_shadows(renderer::Renderer& viewer, const scene::RenderWorldSnapshot& document,
                             const scene::RenderSettings& settings) {
    const auto& casting = document;
    auto        noncasting = casting;
    for (auto& section : noncasting.sections) {
        section.casts_shadows = false;
    }

    auto frame = renderer::frame_options(settings);
    frame.ambient_occlusion = false;
    for (const auto technique : {renderer::Technique::Hard, renderer::Technique::RayTraced}) {
        frame.technique = technique;
        viewer.set_world(casting, true);
        viewer.draw(casting.camera, frame);
        const auto shadowed = linear_sum(viewer.capture_linear());
        const auto update = viewer.set_world(noncasting, true);
        require(!update.mesh_uploads && !update.ray_blas_uploaded && !update.ray_tlas_rebuilt && !update.ray_tlas_refitted &&
                    !update.instance_bytes,
                "Changing caster flags should not republish mesh geometry or refit the TLAS.");
        viewer.draw(noncasting.camera, frame);
        require(linear_sum(viewer.capture_linear()) > shadowed * 1.005,
                "Noncasting placements should allow local light through raster and ray shadow queries.");
    }

    frame.technique = renderer::Technique::Hard;
    frame.output = renderer::Output::ShadowMap;
    viewer.set_world(casting, false);
    viewer.draw(casting.camera, frame);
    const auto shadow_map = viewer.capture();
    viewer.set_world(noncasting, false);
    viewer.draw(noncasting.camera, frame);
    require(viewer.capture() != shadow_map, "A flag-only edit should invalidate the directional shadow map.");

    frame.output = renderer::Output::SurfaceId;
    viewer.draw(noncasting.camera, frame);
    const auto noncasting_ids = viewer.capture_surface_ids().pixels;
    viewer.set_world(casting, true);
    viewer.draw(casting.camera, frame);
    require(std::ranges::any_of(noncasting_ids, [](scene::EntityId id) { return id != 0; }) &&
                viewer.capture_surface_ids().pixels == noncasting_ids,
            "Noncasting placements should still appear in camera surface passes.");

    frame.output = renderer::Output::Occlusion;
    frame.ambient_occlusion = true;
    frame.ray_ambient_occlusion = true;
    viewer.draw(casting.camera, frame);
    const auto occlusion = viewer.capture();
    viewer.set_world(noncasting, true);
    viewer.draw(noncasting.camera, frame);
    require(std::ranges::any_of(occlusion, [](std::uint8_t value) { return value < 220; }) && viewer.capture() == occlusion,
            "Ray ambient occlusion should still intersect noncasting placements.");

    renderer::select_frame_output(frame, renderer::Output::PathReference);
    frame.reference_samples = 1;
    viewer.set_world(casting, true);
    viewer.draw(casting.camera, frame);
    const auto reference = linear_sum(viewer.capture_linear(renderer::Output::PathReference));
    viewer.set_world(noncasting, true);
    require(viewer.path_samples() == 0, "A caster flag edit should reset Path Reference accumulation.");
    viewer.draw(noncasting.camera, frame);
    require(linear_sum(viewer.capture_linear(renderer::Output::PathReference)) > reference,
            "Path Reference direct lighting should skip noncasting placements for shadow queries.");
}

void run(const std::filesystem::path& assets, graphics::ValidationMode validate) {
    const auto  level = scene::open_scene(test::lab_level("Cornell.tscene"));
    const auto  doc = scene::extract_render_world(level.document, level.assets);
    const auto& settings = level.render_settings;
    require(doc.lights.size() == 2 && scene::is_local_light(doc.lights.front().kind) && scene::is_local_light(doc.lights.back().kind),
            "Cornell fixture must exercise both local light kinds.");

    graphics::Device device(validate);
    check_probe_grid_validation(device);
    check_local_shadow_budget(device);
    check_nonblocking_submissions(device);
    renderer::Renderer renderer(device, assets);
    renderer.resize(160, 120);
    auto frame = renderer::frame_options(settings);
    frame.ambient_occlusion = false;
    const auto capture = [&](const scene::RenderWorldSnapshot& scene, renderer::Technique technique) {
        frame.technique = technique;
        test::publish(renderer, scene, technique == renderer::Technique::RayTraced);
        renderer.draw(scene.camera, frame);
        return linear_sum(renderer.capture_linear());
    };

    auto unlit = doc;
    for (auto& light : unlit.lights) {
        light.properties.intensity = 0;
    }
    auto no_shadows = doc;
    for (auto& light : no_shadows.lights) {
        light.properties.shadows = false;
    }

    for (const auto technique : {renderer::Technique::Hard, renderer::Technique::RayTraced}) {
        const auto dark = capture(unlit, technique);
        const auto shadowed = capture(doc, technique);
        EXPECT_EQ(renderer.frame_plan().trace_local_shadows, technique == renderer::Technique::RayTraced);
        const auto unshadowed = capture(no_shadows, technique);
        EXPECT_FALSE(renderer.frame_plan().trace_local_shadows);
        require(shadowed > dark * 1.08, "Point and spot lights must contribute HDR radiance.");
        require(unshadowed > shadowed * 1.005, "Disabling local-light shadows should reveal blocked radiance.");
    }

    test::publish(renderer, doc, true);
    frame.output = renderer::Output::Occlusion;
    frame.ray_ambient_occlusion = true;
    frame.ao_radius = 0.9f;
    frame.ao_intensity = 1;
    renderer.draw(doc.camera, frame);
    const auto contact = renderer.capture();
    frame.ao_intensity = 0;
    renderer.draw(doc.camera, frame);
    const auto open = renderer.capture();
    require(std::ranges::all_of(open, [](std::uint8_t value) { return value == 255; }),
            "Zero-strength ray AO should return full ambient visibility.");
    require(std::ranges::count_if(contact, [](std::uint8_t value) { return value < 220; }) > 200,
            "Ray AO should detect near-field blockers in the Cornell room.");

    check_probe_grid_fallback(renderer, doc, settings);
    check_placement_shadows(renderer, doc, settings);
    check_submission_ring(renderer, doc, settings);
}
} // namespace

TEST(RendererLocalLightingGpu, Contracts) {
    auto const validate = tajs::test::validation();
    run(tajs::test::shader_assets(), validate);
}

TEST(RendererLocalLightingGpu, ShadowArrayReplacementRetainsPublicationOnAllocationFailure) {
    auto const level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto const expanded = scene::extract_render_world(level.document, level.assets);
    ASSERT_EQ(expanded.lights.size(), 2U);
    auto initial = expanded;
    initial.lights.pop_back();

    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(160, 120);
    auto frame = renderer::frame_options(level.render_settings);
    frame.technique = renderer::Technique::Hard;
    frame.ambient_occlusion = false;

    viewer.set_interactive_world(initial, frame);
    viewer.draw(initial.camera, frame);
    auto const initial_image = viewer.capture_linear();
    auto const initial_pages = viewer.local_shadow_pages().resident_pages;
    ASSERT_GT(initial_pages, 0U);
    auto const initial_revision = viewer.world_revision();

    constexpr auto            shadows = graphics::MemorySubsystem::Shadows;
    constexpr auto            shadow_domain = static_cast<std::size_t>(shadows);
    auto const                initial_memory = device.gpu_memory_snapshot();
    auto const                initial_shadow_bytes = initial_memory.subsystem(shadows).allocated_bytes;
    graphics::ResidencyPolicy policy;
    // Allow the new projection buffer to overlap the old one, but leave less than a single depth slice.
    policy.budgets[shadow_domain].hard_bytes = initial_shadow_bytes + 2 * D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    device.set_residency_policy(policy);
    try {
        static_cast<void>(viewer.set_interactive_world(expanded, frame));
        ADD_FAILURE() << "Published a larger atlas despite a required shadow allocation failure.";
    } catch (graphics::GpuResourceOutOfMemory const& error) {
        EXPECT_NE(std::string_view(error.what()).find("Create local shadow depth array"), std::string_view::npos);
    }
    ASSERT_EQ(viewer.world_revision(), initial_revision);
    auto const denied_memory = device.gpu_memory_snapshot();
    EXPECT_EQ(denied_memory.residency.denied[shadow_domain], initial_memory.residency.denied[shadow_domain] + 1U);
    EXPECT_EQ(denied_memory.subsystem(shadows).allocated_bytes, initial_shadow_bytes);
    viewer.draw(initial.camera, frame);
    EXPECT_EQ(viewer.local_shadow_pages().resident_pages, initial_pages);
    EXPECT_EQ(viewer.local_shadow_pages().updated_pages, 0U);
    EXPECT_EQ(viewer.capture_linear().pixels, initial_image.pixels);

    device.set_residency_policy({});
    viewer.set_interactive_world(expanded, frame);
    EXPECT_NE(viewer.world_revision(), initial_revision);
    viewer.draw(expanded.camera, frame);
    EXPECT_GT(viewer.local_shadow_pages().resident_pages, initial_pages);
    EXPECT_GT(viewer.local_shadow_pages().updated_pages, 0U);
    EXPECT_NE(viewer.capture_linear().pixels, initial_image.pixels);
}

TEST(RendererLocalLightingGpu, AreaLightVisibility) {
    using namespace tajs;
    auto       level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto const room = scene::extract_render_world(level.document, level.assets);
    auto const point = std::ranges::find(room.lights, scene::LightKind::Point, &scene::EvaluatedLight::kind);
    ASSERT_NE(point, room.lights.end());
    auto const lamp = scene::create_entity(level.document, level.assets, scene::EntityTemplate::AreaLight, point->position);
    auto       lit = scene::extract_render_world(level.document, level.assets);
    std::erase_if(lit.lights, [&](auto const& light) { return light.entity != lamp; });
    ASSERT_EQ(lit.lights.size(), 9U);
    auto open = lit;
    for (auto& sample : open.lights) {
        sample.properties.shadows = false;
    }
    auto narrow = open;
    for (auto& sample : narrow.lights) {
        sample.properties.outer_degrees = 30.F;
    }
    auto dark = lit;
    dark.lights.clear();

    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(160, 120);
    auto frame = renderer::frame_options(level.render_settings);
    frame.ambient_occlusion = false;
    for (auto technique : {renderer::Technique::Hard, renderer::Technique::RayTraced}) {
        SCOPED_TRACE(static_cast<int>(technique));
        frame.technique = technique;
        auto const draw = [&](scene::RenderWorldSnapshot const& world) {
            test::publish(viewer, world, technique == renderer::Technique::RayTraced);
            viewer.draw(world.camera, frame);
            return linear_sum(viewer.capture_linear());
        };
        auto const baseline = draw(dark);
        auto const shadowed = draw(lit);
        EXPECT_GT(shadowed, baseline * 1.01);
        EXPECT_EQ(viewer.frame_plan().trace_local_shadows, technique == renderer::Technique::RayTraced);
        auto const unshadowed = draw(open);
        EXPECT_GT(unshadowed, shadowed * 1.001);
        // Keep peak candela fixed while reducing the angular footprint.
        EXPECT_LT(draw(narrow), unshadowed * .99);
    }
}

TEST(RendererLocalLightingGpu, MaskMatchesInlineAcrossLightRows) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(160, 120);
    auto const level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto const room = scene::extract_render_world(level.document, level.assets);
    ASSERT_EQ(room.lights.size(), 2U);

    // Keep the room and both shadow projections fixed. Move the point light
    // to the highest mask bit by padding the light table outside the room.
    auto full = room;
    if (full.lights.front().kind == scene::LightKind::Point)
        std::swap(full.lights.front(), full.lights.back());
    ASSERT_EQ(full.lights.back().kind, scene::LightKind::Point);
    scene::EvaluatedLight distant;
    distant.position = {100.F, 100.F, 100.F};
    distant.properties.range = 1.F;
    distant.properties.intensity = 1.F;
    distant.properties.shadows = false;
    for (unsigned i = 0; i < 62; ++i) {
        distant.entity = 100U + i;
        full.lights.insert(full.lights.begin(), distant);
    }
    auto overflow = full;
    distant.entity = 162U;
    overflow.lights.push_back(distant);
    auto unshadowed = full;
    for (auto& light : unshadowed.lights)
        light.properties.shadows = false;

    FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.gpu_frustum_culling = false;
    frame.gpu_shadow_culling = false;
    auto const draw = [&](scene::RenderWorldSnapshot const& world, bool mask, bool inline_rays) {
        test::publish(viewer, world, true);
        viewer.draw(world.camera, frame);
        auto const& plan = viewer.frame_plan();
        EXPECT_TRUE(plan.available());
        EXPECT_EQ(plan.effective.primary_visibility, frame.primary_visibility);
        EXPECT_TRUE(plan.effective.visibility_buffer());
        EXPECT_EQ(plan.effective.technique, mask || inline_rays ? frame.technique : Technique::Off);
        if (!mask && !inline_rays) {
            EXPECT_FALSE(plan.pass(Stage::Shadow).required);
            EXPECT_FALSE(plan.pass(Stage::LocalShadows).required);
            EXPECT_FALSE(plan.pass(Stage::Visibility).required);
        }
        EXPECT_EQ(plan.executes(Stage::LocalShadowMask), mask);
        EXPECT_EQ(plan.inline_local_shadows(), inline_rays);
        return viewer.capture_linear();
    };
    auto const tolerance = [](float, float expected) { return 2.e-6F * std::max(1.F, std::abs(expected)); };
    {
        tajs::test::visibility_buffer.apply(frame);
        frame.technique = Technique::RayTraced;
        device.set_optional_resources_enabled(false);
        auto const denied = draw(room, false, true);
        EXPECT_TRUE(viewer.frame_plan().capabilities.local_shadow_mask_supported);
        EXPECT_FALSE(viewer.frame_plan().availability.local_shadow_mask_supported);
        device.set_optional_resources_enabled(true);
        test::require_close_images(draw(room, true, false), denied, 3, tolerance, "Retry after mask admission failure");

        {
            auto const masked = draw(full, true, false);
            auto const fallback = draw(overflow, false, true);
            test::require_close_images(masked, fallback, 3, tolerance, "Shadow mask versus inline at the light-row limit");
            auto const open = draw(unshadowed, false, false);
            EXPECT_GT(linear_sum(masked), 0.);
            EXPECT_GT(linear_sum(open), linear_sum(masked) * 1.005);
        }
    }
}
