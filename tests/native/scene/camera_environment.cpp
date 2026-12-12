#include "tests/native/scene/scene_fixture.h"
#include "tests/support/graphics.h"
#include "engine/scene/authoring.h"
#include "engine/scene/document.h"
#include "engine/assets/engine_content.h"
#include "engine/platform/hdr_image.h"
#include "engine/scene/render_settings.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace DirectX;

using tajs::test::require;

void projections() {
    scene::Camera camera;
    camera.near_distance_m = .2F;
    camera.far_distance_m = 0;
    camera.aspect_ratio = 1.25F;
    auto project = [&](float x, float y, float z, float viewport_aspect) {
        return XMVector3TransformCoord(XMVectorSet(x, y, z, 1), camera.projection(viewport_aspect));
    };
    require(std::abs(XMVectorGetZ(project(0, 0, .2F, 2))) < 1e-6F && std::abs(XMVectorGetZ(project(0, 0, 2.F, 2)) - .9F) < 1e-6F,
            "Infinite forward-Z projection must retain the authored near clip and asymptotic depth.");
    require(XMVector4NearEqual(project(.1F, .1F, 1, 2), project(.1F, .1F, 1, .5F), XMVectorReplicate(1e-6F)),
            "An authored aspect ratio must not silently follow the viewport.");
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.near_distance_m = 0;
    camera.far_distance_m = 20;
    camera.orthographic_width_m = 8;
    camera.orthographic_height_m = 4;
    auto const corner = project(4, 2, 10, 2);
    require(std::abs(XMVectorGetX(corner) - 1) < 1e-6F && std::abs(XMVectorGetY(corner) - 1) < 1e-6F &&
                std::abs(XMVectorGetZ(corner) - .5F) < 1e-6F,
            "Orthographic extents and depth must remain metric.");
}

void authored_components() {
    scene::SceneDocument  document;
    assets::AssetDatabase assets;
    auto const            group = scene::create_entity(document, assets, scene::EntityTemplate::Group, {2, 3, 4});
    auto const            camera_id = scene::create_entity(document, assets, scene::EntityTemplate::Camera, {});
    auto const            environment_id = scene::create_entity(document, assets, scene::EntityTemplate::Environment, {});
    auto const            mesh = scene::create_entity(document, assets, scene::EntityTemplate::Box, {});
    auto const            light = scene::create_entity(document, assets, scene::EntityTemplate::PointLight, {});
    auto const            sun = scene::create_entity(document, assets, scene::EntityTemplate::DirectionalLight, {});
    for (auto id : {camera_id, environment_id, mesh, light, sun}) {
        document.set<scene::ParentComponent>(id, {group});
    }
    auto const rotation = XMMatrixRotationRollPitchYaw(.3F, -.4F, .7F);
    document.patch<scene::TransformComponent>(
        group, [&](auto& transform) { XMStoreFloat4x4(&transform.local_basis, XMMatrixScaling(2, 3, 4) * rotation); });
    document.active_camera = camera_id;
    document.active_environment = environment_id;
    document.active_sun = sun;
    // Exercise visibility of exactly the two authored lights, without a generated moon.
    scene::apply_property_edit(document, {environment_id, "environment.clock.enabled", "false"});
    scene::apply_property_edit(document, {camera_id, "camera.far", "0"});
    scene::apply_property_edit(document, {camera_id, "camera.aspect", "1.25"});
    auto       world = scene::extract_render_world(document, assets);
    auto const basis = XMMatrixInverse(nullptr, world.camera.view());
    for (unsigned row = 0; row < 3; ++row) {
        require(XMVector3NearEqual(basis.r[row], rotation.r[row], XMVectorReplicate(.0001F)),
                "Camera orientation must retain roll and ignore parent scale.");
    }
    auto const&    orientation = world.environment.world_to_environment;
    XMFLOAT4 const quaternion{orientation[0], orientation[1], orientation[2], orientation[3]};
    auto const     q = XMLoadFloat4(&quaternion);
    require(XMVector3NearEqual(XMVector3Rotate(rotation.r[1], q), XMVectorSet(0, 1, 0, 0), XMVectorReplicate(.0001F)),
            "Environment sampling must include the complete owning entity orientation.");
    require(world.sections.size() == 1 && world.lights.size() == 2 && world.lights.back().entity == sun &&
                world.lights.back().properties.intensity > 0,
            "The visibility fixture must contain geometry and both light categories.");
    scene::apply_property_edit(document, {group, "visibility.visible", "false"});
    auto const encoded = tajs::test::scene_bytes(assets::new_asset_id(), "Camera visibility", document);
    auto       restored = tajs::test::scene_from_bytes(encoded);
    auto       hidden = scene::extract_render_world(restored, assets);
    require(hidden.sections.empty() && hidden.lights.empty() && hidden.environment.strength == 0,
            "Saved parent visibility must suppress descendant geometry, lights and environment illumination.");
    auto const& optics = restored.get<scene::CameraComponent>(camera_id);
    require(optics.far_distance_m == 0 && optics.aspect_ratio == 1.25F,
            "Infinite depth and fixed aspect must survive the native document codec.");
    scene::apply_property_edit(restored, {group, "visibility.visible", "true"});
    scene::apply_property_edit(restored, {camera_id, "camera.projection", "orthographic"});
    require(restored.get<scene::CameraComponent>(camera_id).far_distance_m > 0,
            "Switching to orthographic projection must replace an incompatible infinite far plane.");
    require(scene::extract_render_world(restored, assets).sections.size() == 1,
            "Showing an authored parent must restore its subtree without recreating assets.");
}

void orthographic_occlusion(std::filesystem::path const& shaders) {
    graphics::Device   device(test::use_warp(), graphics::ValidationMode::Api);
    renderer::Renderer view(device, shaders);
    view.resize(128, 96);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 8;
    world.camera.orthographic_height_m = 6;
    auto background = test::section(1);
    test::set_scale(background, {8, 6, .1F});
    auto blocker = test::section(2);
    test::set_scale(blocker, {1.4F, 1.4F, .5F});
    test::set_translation(blocker, {0, 0, -.3F});
    world.sections = {background, blocker};
    static_cast<void>(test::publish(view, world, false));
    renderer::FrameOptions frame;
    frame.output = renderer::Output::Occlusion;
    frame.ambient_occlusion = true;
    frame.ao_radius = 1;
    frame.ao_intensity = 3;
    view.draw(world.camera, frame);
    auto const nearby = view.capture();
    world.camera.position.z = -12;
    view.camera_moved();
    view.draw(world.camera, frame);
    auto const distant = view.capture();
    unsigned   occluded = 0;
    for (std::size_t pixel = 0; pixel < nearby.size(); pixel += 4) {
        require(std::abs(int(nearby[pixel]) - int(distant[pixel])) <= 1,
                "Orthographic AO must not change scale when the camera moves along its viewing axis.");
        occluded += nearby[pixel] < 245;
    }
    require(occluded > 20, "The orthographic test must render actual ambient occlusion around a foreground object.");
    device.wait_idle();
}
} // namespace

TEST(SceneCameraEnvironmentCpu, LocalSkyAndCameraOwnership) {
    scene::SceneDocument  document;
    assets::AssetDatabase assets;
    auto const            first = scene::create_entity(document, assets, scene::EntityTemplate::Camera, {-2.F, 1.F, -4.F});
    auto const            second = scene::create_entity(document, assets, scene::EntityTemplate::Camera, {3.F, 2.F, -5.F});
    auto const            environment = scene::create_entity(document, assets, scene::EntityTemplate::Environment, {});
    EXPECT_EQ(document.active_camera, 0U);
    EXPECT_EQ(document.active_environment, environment);
    EXPECT_TRUE(assets.records().empty());
    EXPECT_THROW(scene::create_entity(document, assets, scene::EntityTemplate::Environment, {}), std::invalid_argument);

    scene::apply_property_edit(document, {environment, "environment.sky.width", "16"});
    scene::apply_property_edit(document, {environment, "environment.sky.height", "8"});
    scene::apply_property_edit(document, {environment, "environment.clock.hours", "15"});
    scene::apply_property_edit(document, {first, "camera.near", "0.2"});
    scene::apply_property_edit(document, {first, "camera.far", "120"});
    scene::apply_property_edit(document, {second, "camera.projection", "orthographic"});
    scene::apply_property_edit(document, {second, "camera.aperture", "2.8"});
    ASSERT_TRUE(document.get<scene::CameraComponent>(second).inherit_clipping);

    scene::RenderSettings settings{.camera_near_m = .35F, .camera_far_m = 520.F};
    settings = scene::decode_render_settings(scene::encode_render_settings(settings));
    auto const encoded = tajs::test::scene_bytes(assets::new_asset_id(), "Local environment", document);
    auto       restored = tajs::test::scene_from_bytes(encoded);
    auto const automatic = scene::extract_render_world(restored, assets);
    EXPECT_EQ(automatic.camera_entity, first);
    EXPECT_FLOAT_EQ(automatic.camera.near_distance_m, .2F);
    EXPECT_FLOAT_EQ(automatic.camera.far_distance_m, 120.F);
    ASSERT_TRUE(automatic.environment.celestial);
    EXPECT_FLOAT_EQ(automatic.environment.celestial->hours, 15.F);
    ASSERT_TRUE(automatic.environment.encoded);
    EXPECT_TRUE(scene::graph_asset_references(restored).empty());
    auto const explicit_camera = scene::extract_render_world(restored, assets, nullptr, nullptr, nullptr,
                                                             {.entity = second, .clipping = settings.camera_clipping()});
    EXPECT_EQ(explicit_camera.camera_entity, second);
    EXPECT_EQ(explicit_camera.camera.projection_kind, scene::CameraProjection::Orthographic);
    EXPECT_FLOAT_EQ(explicit_camera.camera.position.x, 3.F);
    EXPECT_FLOAT_EQ(explicit_camera.camera.near_distance_m, .35F);
    EXPECT_FLOAT_EQ(explicit_camera.camera.far_distance_m, 520.F);
    EXPECT_FLOAT_EQ(explicit_camera.camera.aperture_f_number, 2.8F);
    restored.active_camera = second;
    EXPECT_EQ(scene::extract_render_world(restored, assets).camera_entity, second);

    scene::apply_property_edit(restored, {environment, "environment.source", "solid_color"});
    scene::apply_property_edit(restored, {environment, "environment.color.r", "0.5"});
    auto const solid = scene::extract_render_world(restored, assets);
    ASSERT_TRUE(solid.environment.encoded);
    EXPECT_FALSE(solid.environment.celestial);
    auto const rgb = platform::decode_radiance_hdr(*solid.environment.encoded);
    EXPECT_NEAR(rgb.pixels[0], .5F, .01F);
    scene::apply_property_edit(restored, {environment, "environment.source", "none"});
    auto const none = scene::extract_render_world(restored, assets);
    EXPECT_FALSE(none.environment.encoded);
    EXPECT_FLOAT_EQ(none.environment.strength, 0.F);
    scene::apply_property_edit(restored, {environment, "environment.source", "procedural_atmosphere"});
    EXPECT_EQ(restored.get<scene::Environment>(environment).procedural_sky.width, 16U);
}

TEST(SceneCameraEnvironmentGpu, Contracts) {
    projections();
    authored_components();
    orthographic_occlusion(tajs::test::shader_assets());
    std::cout << "Camera projections, rolled hierarchy, environment orientation, saved visibility and orthographic AO passed.\n";
}
