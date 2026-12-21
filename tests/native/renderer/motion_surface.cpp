#include "tests/support/primary_cases.h"
#include "application/play_view.h"
#include "engine/scene/authoring.h"
#include "engine/renderer/diagnostics/radiance_outputs.h"
#include <limits>
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/engine_content.h"
#include "engine/scene/geometry_fixture.h"
#include "engine/renderer/geometry/render_resources.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using namespace DirectX;

constexpr unsigned        width = 128;
constexpr unsigned        height = 96;
constexpr scene::EntityId visible_id = 0xFEDC1234'83AB0012ull;
constexpr scene::EntityId other_id = 0x12345678'83AB0012ull;

using tajs::test::require;

struct Projection {
    float x;
    float y;
    float depth;
};

Projection project(XMFLOAT3 position, const scene::Camera& camera, unsigned viewport_width = width, unsigned viewport_height = height) {
    const auto matrix = camera.view() * camera.projection(static_cast<float>(viewport_width) / static_cast<float>(viewport_height));
    XMFLOAT4   clip{};
    XMStoreFloat4(&clip, XMVector4Transform(XMVectorSet(position.x, position.y, position.z, 1.0f), matrix));
    return {0.5f + 0.5f * clip.x / clip.w, 0.5f - 0.5f * clip.y / clip.w, clip.z / clip.w};
}

std::size_t pixel(Projection position, unsigned viewport_width = width, unsigned viewport_height = height) {
    const auto x = static_cast<unsigned>(position.x * static_cast<float>(viewport_width));
    const auto y = static_cast<unsigned>(position.y * static_cast<float>(viewport_height));
    return static_cast<std::size_t>(y) * viewport_width + x;
}

std::array<float, 4> sample(const platform::LinearImage& image, std::size_t pixel_index) {
    const auto* value = image.pixels.data() + 4 * pixel_index;
    return {value[0], value[1], value[2], value[3]};
}

void check_motion(std::array<float, 4> value, float x, float y, float depth) {
    require(value[3] == 1.0f && std::abs(value[0] - x) < 0.0001f && std::abs(value[1] - y) < 0.0001f &&
                std::abs(value[2] - depth) < 0.0001f,
            "Surface motion must match the previous camera and object projection of the same raster point.");
}

void run(const std::filesystem::path& assets, graphics::ValidationMode validate) {
    graphics::Device   device(validate);
    renderer::Renderer viewer(device, assets);
    viewer.resize(width, height);
    auto document = test::world();
    document.camera.position = {0, 0, -6};
    document.lights.front().properties.intensity = 0;
    auto offscreen = test::section(81);
    test::set_translation(offscreen, {50, 0, 0});
    auto box = test::section(visible_id);
    test::set_translation(box, {-0.9f, 0, 0});
    auto other = box;
    other.id = other_id;
    other.transform._41 = 1.5f;
    // The two visible rows compact past the off-screen row. The visible IDs share their low 32 bits.
    document.sections = {offscreen, box, other};
    test::publish(viewer, document, false);

    renderer::FrameOptions frame;
    frame.capture_guides = true;
    frame.output = renderer::Output::SurfaceId;
    const auto     render = [&] { viewer.draw(document.camera, frame); };
    const XMFLOAT3 front{box.transform._41, box.transform._42, -0.5f * box.transform._33};
    const XMFLOAT3 other_front{other.transform._41, other.transform._42, -0.5f * other.transform._33};
    const auto     box_initial = project(front, document.camera);
    const auto     other_initial = project(other_front, document.camera);
    render();
    auto ids = viewer.capture_surface_ids();
    require(ids.width == width && ids.height == height && ids.pixels.size() == static_cast<std::size_t>(width) * height,
            "Surface ID capture must retain the viewport extent.");
    require(ids.pixels.front() == 0 && ids.pixels[pixel(box_initial)] == visible_id && ids.pixels[pixel(other_initial)] == other_id &&
                std::ranges::find(ids.pixels, offscreen.id) == ids.pixels.end(),
            "Surface IDs must preserve both words and follow the original row through culling.");
    const auto ids_preview = viewer.capture();
    require(ids_preview[0] == 0 && ids_preview[1] == 0 && ids_preview[2] == 0 && ids_preview[4 * pixel(box_initial)] > 0,
            "Surface ID preview should color covered IDs and keep the background black.");
    require(sample(viewer.capture_linear(renderer::Output::MotionVectors), pixel(box_initial))[3] == 0.0f,
            "A first raster frame has no previous correspondence.");

    frame.output = renderer::Output::MotionVectors;
    render();
    check_motion(sample(viewer.capture_linear(frame.output), pixel(box_initial)), 0, 0, box_initial.depth);
    const auto still_preview = viewer.capture();
    require(still_preview[4 * pixel(box_initial)] >= 127 && still_preview[4 * pixel(box_initial)] <= 128,
            "Motion preview should show a stationary covered surface at the center of its signed range.");

    document.sections[1].transform._41 += 0.11f;
    test::publish(viewer, document, false);
    document.sections[1].transform._41 += 0.29f;
    test::publish(viewer, document, false);
    const XMFLOAT3 moved_front{front.x + 0.4f, front.y, front.z};
    const auto     moved = project(moved_front, document.camera);
    render();
    const auto raster_move = viewer.capture_linear(frame.output);
    check_motion(sample(raster_move, pixel(moved)), box_initial.x - moved.x, 0, box_initial.depth);
    check_motion(sample(raster_move, pixel(other_initial)), 0, 0, other_initial.depth);

    document.camera.position.x += 0.25f;
    const auto camera_move = project(moved_front, document.camera);
    render();
    check_motion(sample(viewer.capture_linear(frame.output), pixel(camera_move)), moved.x - camera_move.x, 0, moved.depth);

    const auto culled = viewer.capture_surface_ids().pixels;
    frame.gpu_frustum_culling = false;
    render();
    require(viewer.capture_surface_ids().pixels == culled, "Direct and compacted raster IDs must agree exactly.");
    check_motion(sample(viewer.capture_linear(frame.output), pixel(camera_move)), 0, 0, camera_move.depth);

    // Streaming can replace an owner without changing the visible entity,
    // mesh or placement. The unrelated row keeps its own history.
    document.sections[1].foliage_owner = 19;
    test::publish(viewer, document, false);
    render();
    auto const replaced = viewer.capture_linear(frame.output);
    require(viewer.capture_surface_ids().pixels[pixel(camera_move)] == visible_id && sample(replaced, pixel(camera_move))[3] == 0,
            "A new foliage owner must not inherit motion from the previous source.");
    auto const stationary = project(other_front, document.camera);
    check_motion(sample(replaced, pixel(stationary)), 0, 0, stationary.depth);
    render();
    check_motion(sample(viewer.capture_linear(frame.output), pixel(camera_move)), 0, 0, camera_move.depth);

    // An ID removed between draws has no correspondence when restored, even at identical coordinates.
    const auto restored = document.sections[1];
    document.sections.erase(document.sections.begin() + 1);
    test::publish(viewer, document, false);
    document.sections.insert(document.sections.begin() + 1, restored);
    test::publish(viewer, document, false);
    render();
    require(viewer.capture_surface_ids().pixels[pixel(camera_move)] == visible_id &&
                sample(viewer.capture_linear(frame.output), pixel(camera_move))[3] == 0,
            "A removed and reinserted ID must not inherit the earlier transform.");
    render();
    check_motion(sample(viewer.capture_linear(frame.output), pixel(camera_move)), 0, 0, camera_move.depth);

    viewer.reset_surface_history();
    render();
    require(sample(viewer.capture_linear(frame.output), pixel(camera_move))[3] == 0,
            "Explicit scene replacement must clear motion correspondence.");
    viewer.resize(96, 80);
    render();
    const auto resized = viewer.capture_linear(frame.output);
    require(resized.width == 96 && resized.height == 80 &&
                sample(resized, pixel(project(moved_front, document.camera, 96, 80), 96, 80))[3] == 0,
            "Resize must reset motion and publish the new viewport extent.");

    frame.output = renderer::Output::Lighting;
    frame.temporal_antialiasing = true;
    constexpr unsigned resized_width = 96, resized_height = 80;
    // Two queued temporal frames use Halton (0.5, 1/3) then (0.25, 2/3). Motion includes both jitters.
    viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
    viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
    const auto jittered = project(moved_front, document.camera, resized_width, resized_height);
    check_motion(sample(viewer.capture_linear(renderer::Output::MotionVectors), pixel(jittered, resized_width, resized_height)),
                 0.25f / resized_width, (1.0f / 3.0f) / resized_height, jittered.depth);
    frame.temporal_antialiasing = false;

    auto cutout = test::open_source_world(test::lab_directory / "Sources" / "Textured.gltf");
    viewer.resize(width, height);
    viewer.reset_surface_history();
    frame.output = renderer::Output::SurfaceId;
    test::publish(viewer, cutout, false);
    viewer.draw(cutout.camera, frame);
    auto masked = viewer.capture_surface_ids();
    cutout.sections.front().material.alpha_cutoff = 0;
    test::publish(viewer, cutout, false);
    viewer.draw(cutout.camera, frame);
    const auto opaque = viewer.capture_surface_ids();
    bool       saw_hole = false;
    for (std::size_t i = 0; i < opaque.pixels.size(); ++i) {
        saw_hole |= masked.pixels[i] == 0 && opaque.pixels[i] == cutout.sections.front().id;
    }
    require(saw_hole, "Alpha-masked pixels must leave the raw surface ID cleared.");

    scene::Camera hierarchy_camera;
    hierarchy_camera.position = {0, 0, -6};
    auto                  hierarchy = scene::create_default_scene(hierarchy_camera);
    assets::AssetDatabase hierarchy_assets;
    const auto            mesh_id = tajs::assets::engine_primitive_id(assets::PrimitiveKind::Box);
    hierarchy.next_entity_id = 12;
    scene::EntityRecord child;
    child.id = 10;
    child.parent = 11;
    child.components.static_mesh = scene::StaticMeshComponent{.mesh = mesh_id};
    scene::EntityRecord group;
    group.id = 11;
    group.position.x = -0.4f;
    static_cast<void>(hierarchy.insert(child));
    static_cast<void>(hierarchy.insert(group));

    viewer.reset_surface_history();
    frame.output = renderer::Output::MotionVectors;
    viewer.set_world(scene::extract_render_world(hierarchy, hierarchy_assets), true);
    viewer.draw(hierarchy_camera, frame, renderer::FrameExecution::Queued);
    const auto before_group_move = project({-0.4f, 0, -0.5f}, hierarchy_camera);
    hierarchy.patch<scene::TransformComponent>(group.id, [](auto& transform) { transform.position.x = 0.6f; });
    const auto publication = viewer.set_world(scene::extract_render_world(hierarchy, hierarchy_assets), true);
    require(publication.ray_tlas_refitted && !publication.ray_blas_uploaded,
            "Moving a group must refit the child's world-space TLAS placement and retain mesh BLAS data.");
    viewer.draw(hierarchy_camera, frame, renderer::FrameExecution::Queued);
    const auto after_group_move = project({0.6f, 0, -0.5f}, hierarchy_camera);
    const auto location = pixel(after_group_move);
    require(viewer.capture_surface_ids().pixels[location] == child.id,
            "A group transform must move its child without replacing the child's surface ID.");
    check_motion(sample(viewer.capture_linear(frame.output), location), before_group_move.x - after_group_move.x, 0,
                 before_group_move.depth);

    scene::remove_entity(hierarchy, group.id);
    viewer.set_world(scene::extract_render_world(hierarchy, hierarchy_assets), true);
    viewer.draw(hierarchy_camera, frame);
    require(viewer.capture_surface_ids().pixels[location] == child.id,
            "Removing the group should preserve the child's world position and surface identity.");
    check_motion(sample(viewer.capture_linear(frame.output), location), 0, 0, after_group_move.depth);
}

TEST(RendererMotionSurfaceCpu, RadianceDiagnostics) {
    using namespace renderer;
    std::array<float, 12> rgb{std::numeric_limits<float>::quiet_NaN(), 0, 0, 1, 0, -std::numeric_limits<float>::infinity(), 0, 1, 0, 1, 2,
                              std::numeric_limits<float>::quiet_NaN()};
    transform_radiance_output(Output::InvalidValues, rgb);
    EXPECT_EQ(rgb, (std::array<float, 12>{1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 1}));
    std::array<float, 4> hdr{0, 4, 0, .5F};
    transform_radiance_output(Output::FinalHdr, hdr);
    EXPECT_FLOAT_EQ(hdr[1], 4.F);
    transform_radiance_output(Output::SceneLuminance, hdr);
    EXPECT_FLOAT_EQ(hdr[0], 4.F * .7152F);
    transform_radiance_output(Output::PreExposure, hdr);
    EXPECT_EQ(hdr, (std::array<float, 4>{1, 1, 1, 1}));
}

TEST(RendererMotionSurfaceCpu, PrimaryTraceDiagnostics) {
    using namespace renderer;
    FrameOptions frame;
    frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    scene::Camera camera{};
    camera.position = {0, 0, -1};
    XMFLOAT4X4 inverse{};
    XMStoreFloat4x4(&inverse, XMMatrixIdentity());
    core::LinearImage image{2, 1, {.5F, 0, 0, 1, 1, 0, 0, 1}};
    auto              traced = image;
    transform_trace_output(Output::TraceType, traced, frame, camera, inverse);
    EXPECT_EQ(traced.pixels[0], 3.F);
    EXPECT_EQ(traced.pixels[7], 0.F);
    traced = image;
    camera.projection_kind = scene::CameraProjection::Perspective;
    transform_trace_output(Output::RayHitDistance, traced, frame, camera, inverse);
    EXPECT_NEAR(traced.pixels[0], std::sqrt(2.5F), 1e-6F);
    camera.projection_kind = scene::CameraProjection::Orthographic;
    transform_trace_output(Output::RayHitDistance, image, frame, camera, inverse);
    EXPECT_FLOAT_EQ(image.pixels[0], .5F);
    EXPECT_EQ(image.pixels[4], 0.F);
}

TEST(RendererMotionSurfaceGpu, SkinnedDisocclusion) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto foreground = test::section(visible_id);
    foreground.material.unlit = true;
    foreground.material.base_color = {1, 0, 0};
    auto background = test::section(other_id);
    background.material.unlit = true;
    background.material.base_color = {0, 0, 1};
    test::set_scale(background, {12, 9, 1});
    test::set_translation(background, {0, 0, 2});

    // One rigid joint moves the surface without changing the instance transform.
    auto bind = *foreground.mesh;
    bind.skin_vertices.assign(bind.vertices.size(), {0, 1});
    bind.skin_influences = {{0, 1}};
    auto skin = [&](float offset, std::shared_ptr<assets::MeshAsset const> const& previous) {
        XMFLOAT4X4 joint;
        XMStoreFloat4x4(&joint, XMMatrixTranslation(offset, 0, 0));
        auto mesh = std::make_shared<assets::MeshAsset>(assets::deform_mesh(bind, {}, std::array{joint}, previous.get()));
        mesh->previous_pose_source = previous;
        return mesh;
    };
    foreground.mesh = skin(0, {});
    world.sections = {foreground, background};
    renderer::FrameOptions frame;
    frame.capture_guides = true;
    frame.temporal_antialiasing = true;
    frame.ambient_occlusion = false;
    frame.technique = renderer::Technique::Off;
    test::publish(viewer, world, false);
    viewer.draw(world.camera, frame);
    auto const first = project({0, 0, -.5F}, world.camera);
    auto const wall = project({0, 0, 1.5F}, world.camera);
    auto const revealed = pixel(first);
    ASSERT_EQ(viewer.capture_surface_ids().pixels[revealed], visible_id);
    ASSERT_NEAR(sample(viewer.capture_linear(), revealed)[0], 1.F, .001F);

    world.camera.position.x = .125F;
    world.sections.front().mesh = skin(1.5F, foreground.mesh);
    frame.exposure_ev = 2.F; // Only the display changes. The guide sequence must continue.
    test::publish(viewer, world, false);
    viewer.draw(world.camera, frame);
    auto const second = project({1.5F, 0, -.5F}, world.camera);
    auto const moved = pixel(second);
    auto const ids = viewer.capture_surface_ids();
    ASSERT_EQ(ids.pixels[moved], visible_id);
    ASSERT_EQ(ids.pixels[revealed], other_id);
    auto const motion = viewer.capture_linear(renderer::Output::MotionVectors);
    auto const normals = viewer.capture_linear(renderer::Output::Normals);
    auto const color = viewer.capture_linear();
    // Halton phases 1 -> 2 contribute (+1/4,+1/3) pixels of backward motion.
    check_motion(sample(motion, moved), first.x - second.x + .25F / width, (1.F / 3.F) / height, first.depth);
    check_motion(sample(motion, revealed), wall.x - project({0, 0, 1.5F}, world.camera).x + .25F / width, (1.F / 3.F) / height, wall.depth);
    EXPECT_NEAR(sample(normals, moved)[2], -1.F, .001F);
    // The background has a valid previous transform but was hidden by a nearer
    // red surface. Reprojection must not import its radiance into the blue wall.
    EXPECT_NEAR(sample(color, revealed)[0], 0.F, .001F);
    EXPECT_NEAR(sample(color, revealed)[2], 1.F, .001F);
}

TEST(RendererMotionSurfaceGpu, RestartedPlayCannotReuseMotionAtMatchingLocalRevisions) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            box = scene::create_entity(level, database, scene::EntityTemplate::Box, {0, 0, 6});
    auto                  frame = runtime::PlaySession(level, database).publish();
    auto const            old = frame;
    application::PlayView view;
    view.activate(frame.version.epoch);
    renderer::FrameOptions options;
    options.capture_guides = true;
    options.output = renderer::Output::MotionVectors;
    auto const center = width * (height / 2) + width / 2;
    auto const motion_valid = [&] {
        EXPECT_TRUE(view.apply(viewer, frame, options));
        EXPECT_EQ(view.submit(frame.version, [&] { viewer.draw(frame.camera, options); }), 0U);
        EXPECT_EQ(viewer.capture_surface_ids().pixels[center], box);
        return sample(viewer.capture_linear(options.output), center)[3];
    };
    EXPECT_EQ(motion_valid(), 0.F);
    EXPECT_EQ(motion_valid(), 1.F);
    frame = runtime::PlaySession(level, database).publish();
    ASSERT_NE(old.version.epoch, frame.version.epoch);
    ASSERT_EQ(old.version.scene, frame.version.scene);
    ASSERT_EQ(old.version.motion, frame.version.motion);
    // Restore wins after preparation and before the device call. Reject the
    // actual submission, not just its bookkeeping after presentation.
    view.activate(frame.version.epoch);
    bool presented = false;
    EXPECT_FALSE(view.submit(old.version, [&] { presented = true; }));
    EXPECT_FALSE(presented);
    EXPECT_EQ(motion_valid(), 0.F) << "The restarted World has never supplied a previous frame.";
    EXPECT_FALSE(view.apply(viewer, old, options));
    EXPECT_EQ(motion_valid(), 1.F);
}

TEST(RendererMotionSurfaceGpu, SkippedPlayPoseCannotSupplyThePreviousSurface) {
    using namespace std::chrono_literals;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            cloth = scene::create_entity(level, database, scene::EntityTemplate::ClothPanel, {-1, 0, 6});
    auto const            box = scene::create_entity(level, database, scene::EntityTemplate::Box, {1, 0, 6});
    runtime::PlaySession  play(level, database);
    auto const            first = play.publish();
    graphics::Device      device(test::validation());
    renderer::Renderer    viewer(device, test::shader_assets());
    viewer.resize(width, height);
    application::PlayView view;
    view.activate(first.version.epoch);
    renderer::FrameOptions options;
    options.capture_guides = true;
    options.output = renderer::Output::MotionVectors;
    auto const draw = [&](runtime::PlayPublication const& frame, unsigned skipped, float cloth_history, float box_history) {
        ASSERT_TRUE(view.apply(viewer, frame, options));
        ASSERT_EQ(view.submit(frame.version, [&] { viewer.draw(frame.camera, options); }), skipped);
        auto const ids = viewer.capture_surface_ids();
        auto const motion = viewer.capture_linear(options.output);
        auto const check = [&](float x, scene::EntityId id, float valid) {
            auto const at = pixel(project({x, 0, 6}, frame.camera), width, height);
            ASSERT_EQ(ids.pixels[at], id);
            EXPECT_EQ(sample(motion, at)[3], valid) << "entity " << id << " at sequence " << frame.version.sequence;
        };
        check(-1, cloth, cloth_history);
        check(1, box, box_history);
    };
    draw(first, 0, 0, 0);
    play.advance(20ms);
    auto const middle = play.publish();
    ASSERT_TRUE(view.apply(viewer, middle, options));
    play.advance(20ms);
    // The cloth carries positions from the skipped pose. Only the rigid
    // surface has a proven correspondence to the first submitted frame.
    draw(play.publish(), 1, 0, 1);
    play.advance(20ms);
    draw(play.publish(), 0, 1, 1);
}

TEST(RendererMotionSurfaceGpu, IsolatedViewHistories) {
    graphics::Device   device(test::validation());
    auto               resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer edited(device, test::shader_assets(), resources);
    renderer::Renderer steady(device, test::shader_assets(), resources);
    auto               world = test::world();
    world.camera.position = {0, 0, -6};
    auto box = test::section(visible_id);
    box.material.unlit = true;
    box.material.base_color = {.5F, .25F, .125F};
    world.sections.push_back(box);
    for (auto* view : {&edited, &steady}) {
        view->resize(width, height);
        test::publish(*view, world, true);
    }
    renderer::FrameOptions temporal;
    temporal.capture_guides = true;
    temporal.temporal_antialiasing = true;
    temporal.ambient_occlusion = false;
    temporal.technique = renderer::Technique::Off;
    auto               frame = temporal;
    auto               camera = world.camera;
    constexpr unsigned smaller_width = 100, smaller_height = 80;
    // The unchanged eye must see consecutive Halton phases, even when the
    // other view discards all correspondence or restarts just its TAA filter.
    constexpr std::array<XMFLOAT2, 6> jitter{
        {{0, 1.F / 6}, {-.25F, -1.F / 6}, {.25F, 7.F / 18}, {-.375F, 1.F / 18}, {.125F, -5.F / 18}, {-.125F, 5.F / 18}}};
    auto const front = project({0, 0, -.5F}, world.camera);
    for (unsigned step = 0; step < jitter.size(); ++step) {
        SCOPED_TRACE(step);
        if (step == 1) {
            edited.resize(smaller_width, smaller_height);
        } else if (step == 2) {
            camera.position.x = .25F;
            edited.reset_surface_history();
        } else if (step == 4) {
            tajs::test::software_primary.apply(frame);
        }
        edited.draw(camera, frame);
        auto const a = edited.capture_linear(renderer::Output::MotionVectors);
        auto const middle = sample(a, (a.height / 2) * a.width + a.width / 2);
        if (step < 3) {
            EXPECT_EQ(middle[3], 0.F);
        } else {
            // Switching primary visibility restarts the
            // jitter sequence. Geometry correspondence remains valid.
            auto const sign = step == 4 ? -1.F : 1.F;
            EXPECT_EQ(edited.frame_plan().effective.software_primary(), step >= 4);
            check_motion(middle, sign * .25F / smaller_width, sign / (3.F * smaller_height), front.depth);
        }

        steady.draw(world.camera, temporal);
        auto const b = steady.capture_linear(renderer::Output::MotionVectors);
        ASSERT_EQ(b.width, width);
        ASSERT_EQ(b.height, height);
        if (step) {
            check_motion(sample(b, pixel(front)), (jitter[step - 1].x - jitter[step].x) / width,
                         (jitter[step - 1].y - jitter[step].y) / height, front.depth);
        }
    }

    renderer::FrameOptions reference;
    reference.output = renderer::Output::PathReference;
    reference.reference_bounces = 1;
    reference.reference_samples = 1;
    steady.draw(world.camera, reference);
    auto const raw = steady.capture_linear(reference.output);
    ASSERT_GT(sample(raw, pixel(front))[0], 0.F);
    frame.path_transport = true;
    tajs::test::visibility_buffer.apply(frame);
    frame.reference_bounces = 1;
    frame.reference_samples = 1;
    frame.reference_denoise = true;
    edited.draw(camera, frame);
    ASSERT_TRUE(edited.frame_plan().executes(renderer::Stage::Denoise));
    auto const interactive = edited.capture_linear();
    edited.reset_surface_history();
    frame.reference_denoise = false;
    edited.draw(camera, frame);
    EXPECT_TRUE(interactive.pixels == edited.capture_linear().pixels);

    reference.reference_denoise = true;
    reference.temporal_antialiasing = true;
    reference.fsr_quality = 2U;
    steady.draw(world.camera, reference);
    EXPECT_FALSE(steady.frame_plan().executes(renderer::Stage::Reference));
    EXPECT_FALSE(steady.frame_plan().executes(renderer::Stage::Denoise));
    EXPECT_FALSE(steady.frame_plan().executes(renderer::Stage::Upscaling));
    EXPECT_TRUE(raw.pixels == steady.capture_linear(reference.output).pixels);
    // Also rerender from a clean independent history with the same requests.
    edited.resize(width, height);
    edited.draw(world.camera, reference);
    ASSERT_TRUE(edited.frame_plan().executes(renderer::Stage::Reference));
    EXPECT_TRUE(raw.pixels == edited.capture_linear(reference.output).pixels);
}
TEST(RendererMotionSurfaceGpu, MorphSkinAndBounds) {
    using namespace renderer;
    graphics::Device device(test::validation());
    for (auto name : std::array<std::string_view, 4>{"geo-rigid", "geo-morph", "geo-skin", "geo-deform"}) {
        SCOPED_TRACE(std::string(name));
        // Rigid and single-joint controls share their projected movement but
        // use independent transform and vertex-history paths.
        float const lower = name == "geo-morph" ? 0.F : .25F;
        float const upper = name == "geo-morph" ? .5F : name == "geo-deform" ? .75F : .25F;
        Renderer    view(device, test::shader_assets());
        view.resize(width, height);
        auto       world = scene::geometry_fixture(name);
        auto       frame = geometry_fixture_options(Output::MotionVectors);
        auto const depth = (2.F - world.camera.near_distance_m) / (world.camera.far_distance_m - world.camera.near_distance_m);
        float      previous = 0;
        for (auto const& [step, amplitude] :
             std::array{std::pair{0U, 0.F}, std::pair{16U, 1.F}, std::pair{32U, 0.F}, std::pair{48U, -1.F}, std::pair{64U, 0.F}}) {
            SCOPED_TRACE(step);
            if (step)
                scene::pose_geometry_fixture(world, step);
            auto const upload = view.set_interactive_world(world, frame);
            if (step)
                EXPECT_EQ(upload.gpu_deformed_bounds, name == "geo-rigid" ? 0U : 1U);
            view.draw(world.camera, frame);
            ASSERT_TRUE(view.frame_plan().effective.visibility_buffer());
            ASSERT_FALSE(view.frame_plan().executes(Stage::Lighting));
            auto const motion = view.capture_linear(Output::MotionVectors);
            auto const z = view.capture_linear(Output::Depth);
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x) {
                    float const local_y = 1.5F - (float(y) + .5F) / 32.F;
                    float const displacement = lower + (upper - lower) * (.5F + .5F * local_y);
                    float const local_x = (float(x) + .5F) / 32.F - 2.F - amplitude * displacement;
                    bool const  covered = std::abs(local_x) < 1.F && std::abs(local_y) < 1.F;
                    auto const  index = y * width + x;
                    ASSERT_NEAR(z.pixels[index * 4], covered ? depth : 1.F, .00001F);
                    if (step && covered)
                        check_motion(sample(motion, index), (previous - amplitude) * displacement / 4.F, 0, depth);
                    else
                        ASSERT_EQ(sample(motion, index)[3], 0.F);
                }
            previous = amplitude;
            auto const plain = view.capture();
            view.draw(world.camera, frame);
            auto const still = view.capture();
            auto const stationary = view.capture_linear(Output::MotionVectors);
            view.draw(world.camera, frame, FrameExecution::Wait, &world.bounds);
            auto const outlined = view.capture();
            ASSERT_EQ(still.size(), outlined.size());
            // The orthographic 4x3 projection is 32 pixels per meter. Each
            // line may rasterize on either side of an exact pixel boundary.
            float const             left = 32.F + 32.F * amplitude * (amplitude < 0 ? upper : lower);
            float const             right = 96.F + 32.F * amplitude * (amplitude < 0 ? lower : upper);
            std::array<unsigned, 4> sides{};
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x) {
                    unsigned const i = 4 * (y * width + x);
                    if (still[i] == outlined[i] && still[i + 1] == outlined[i + 1] && still[i + 2] == outlined[i + 2])
                        continue;
                    float const px = float(x) + .5F, py = float(y) + .5F;
                    ASSERT_TRUE(px >= left - 1.F && px <= right + 1.F && py >= 15.F && py <= 81.F);
                    std::array const edge{std::abs(px - left) <= 1.F, std::abs(px - right) <= 1.F, std::abs(py - 16.F) <= 1.F,
                                          std::abs(py - 80.F) <= 1.F};
                    ASSERT_NE(std::ranges::find(edge, true), edge.end());
                    for (unsigned j = 0; j < 4; ++j)
                        sides[j] += edge[j];
                }
            for (auto count : sides)
                EXPECT_GE(count, 62U);
            EXPECT_EQ(stationary.pixels, view.capture_linear(Output::MotionVectors).pixels);
            if (step)
                EXPECT_NE(plain, still);
        }
    }
}
} // namespace

TEST(RendererMotionSurfaceGpu, Contracts) {
    auto const validate = tajs::test::validation();
    run(tajs::test::shader_assets(), validate);
}
