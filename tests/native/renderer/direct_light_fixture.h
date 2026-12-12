#pragma once

#include "tests/support/render_fixture.h"

namespace tajs::test::direct_light {
inline scene::EvaluatedStaticMeshSection square(scene::EntityId id, bool positive_z) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-0.5F, -0.5F, 0};
    mesh->max = {0.5F, 0.5F, 0};
    for (auto const corner : {DirectX::XMFLOAT2{-0.5F, -0.5F}, {0.5F, -0.5F}, {0.5F, 0.5F}, {-0.5F, 0.5F}}) {
        assets::MeshVertex vertex;
        vertex.position = {corner.x, corner.y, 0};
        vertex.normal = {0, 0, positive_z ? 1.F : -1.F};
        mesh->vertices.push_back(vertex);
    }
    if (positive_z) {
        mesh->indices = {0, 1, 2, 0, 2, 3};
    } else {
        mesh->indices = {0, 2, 1, 0, 3, 2};
    }
    scene::EvaluatedStaticMeshSection section;
    section.id = id;
    section.mesh = std::move(mesh);
    section.material.double_sided = false;
    section.material.specular_factor = 0;
    DirectX::XMStoreFloat4x4(&section.transform, DirectX::XMMatrixIdentity());
    return section;
}

inline scene::RenderWorldSnapshot two_banks() {
    scene::RenderWorldSnapshot world;
    world.environment.strength = 0;
    world.camera.position = {0, 0, -3};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = .02F;
    auto receiver = square(1, false);
    receiver.material.base_color = {1, 1, 1};
    auto blocker = square(2, false);
    blocker.material.double_sided = true;
    test::set_scale(blocker, {.4F, .4F, 1.F});
    test::set_translation(blocker, {.375F, 0, -.5F});
    world.sections = {receiver, blocker};
    // Exactly half the lights are blocked. Off-axis positions and different
    // power across the two banks make stale visibility and missing weights visible.
    for (unsigned i = 0; i < 32; ++i) {
        scene::EvaluatedLight light;
        light.entity = i + 3;
        light.kind = scene::LightKind::Point;
        light.position = {i < 16 ? .75F : -.75F, (static_cast<float>(i % 16) - 7.5F) * .03F, -1};
        light.properties.intensity = i < 16 ? 2.F : 1.F;
        light.properties.shadows = true;
        light.properties.range = 0;
        light.properties.color = {1, 1, 1};
        world.lights.push_back(light);
    }
    return world;
}

inline void switch_banks(scene::RenderWorldSnapshot& world) {
    test::set_translation(world.sections[1], {-.375F, 0, -.5F});
    for (unsigned i = 0; i < 16; ++i) {
        world.lights[i].properties.intensity = .5F;
    }
}
} // namespace tajs::test::direct_light
