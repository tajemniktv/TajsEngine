#pragma once

#include "tests/support/render_fixture.h"

#include <array>
#include <cmath>
#include <memory>

namespace tajs::test::route {
// One continuous path per environment. The two middle positions pass an
// emitter behind the camera. The last step exposes newly visible receivers.
inline constexpr std::array<float, 6> travel{-.45F, -.2F, 0.F, .3F, .6F, 1.5F};

inline std::shared_ptr<assets::MeshAsset const> panel() {
    auto               mesh = std::make_shared<assets::MeshAsset>();
    constexpr unsigned side = 48;
    mesh->min = {-8, -4, -.08F};
    mesh->max = {8, 4, .08F};
    for (unsigned y = 0; y <= side; ++y) {
        for (unsigned x = 0; x <= side; ++x) {
            float const u = float(x) / side;
            float const v = float(y) / side;
            float const z = .08F * std::sin(12.F * u) * std::cos(16.F * v);
            mesh->vertices.push_back(
                {.position = {16.F * u - 8.F, 8.F * v - 4.F, z}, .normal = {0, 0, -1}, .uv = {u, v}, .tangent = {1, 0, 0, -1}});
            if (x != side && y != side) {
                unsigned const i = y * (side + 1U) + x;
                mesh->indices.insert(mesh->indices.end(), {i, i + side + 1U, i + 1U, i + 1U, i + side + 1U, i + side + 2U});
            }
        }
    }
    return mesh;
}

inline scene::RenderWorldSnapshot make_world(bool outside) {
    auto scene = test::world();
    scene.camera.far_distance_m = 30.F;
    scene.camera.vertical_fov_degrees = 48.F;
    scene.environment.strength = outside ? .4F : .03F;
    scene.lights.front().entity = 90;
    scene.lights.front().properties.direction = {-.9F, .15F, -.46F};
    scene.lights.front().properties.intensity = outside ? 4.F : 1.F;
    scene.lights.front().properties.shadows = true;
    for (unsigned i = 0; i < 3; ++i) {
        tajs::scene::EvaluatedLight light;
        light.entity = 91U + i;
        light.kind = tajs::scene::LightKind::Spot;
        light.properties.direction = {0, 0, 1};
        light.properties.inner_degrees = 20;
        light.properties.outer_degrees = 48;
        light.position = {float(i) * 2.F - 2.F, 1.F, -3.F};
        light.properties.intensity = 4.F;
        light.properties.range = 10.F;
        light.properties.shadows = true;
        scene.lights.push_back(light);
    }
    auto box = [&](unsigned id, DirectX::XMFLOAT3 center, DirectX::XMFLOAT3 scale) -> auto& {
        auto& row = scene.sections.emplace_back(test::section(id));
        test::set_translation(row, center);
        test::set_scale(row, scale);
        row.material.base_color = {.55F, .55F, .55F};
        row.material.roughness = .65F;
        return row;
    };
    auto& receiver = scene.sections.emplace_back(test::section(1));
    receiver.mesh = panel();
    receiver.material.base_color = {.65F, .6F, .55F};
    receiver.material.double_sided = true;
    receiver.material.roughness = .31F;
    receiver.material.metallic = .5F;
    auto& emitter = box(2, {-1, 0, -2}, {.8F, 1.3F, .18F});
    emitter.material.base_color = {0, 0, 0};
    emitter.material.emission = {3.F, .7F, .12F};
    // This caster is left of the visible frustum for the entire indoor route.
    box(3, {-4.5F, .75F, -2.3F}, {.65F, 1.3F, .65F});
    box(4, {0, -1.55F, -2.F}, {16, .1F, 10});
    box(5, {1.45F, -.85F, -1.5F}, {.4F, 1.4F, .5F}).material.base_color = {.14F, .55F, .08F};
    if (!outside) {
        box(6, {0, 2.25F, -2.F}, {16, .1F, 12});
        box(7, {-5.F, 0, -2.F}, {.1F, 6, 12});
        box(8, {5.F, 0, -2.F}, {.1F, 6, 12});
        box(9, {0, 0, -8.F}, {10, 6, .1F});
    }
    return scene;
}

inline void pose(scene::RenderWorldSnapshot& world, bool outside, unsigned index) {
    constexpr std::array<float, travel.size()> depth{-1.6F, -2.2F, -6.F, -6.F, -2.2F, -1.6F};
    auto const                                 x = travel.at(index);
    world.camera.position = {x * (outside ? 2.4F : 1.F), 0.F, -4.5F};
    test::set_translation(world.sections[1], {x, 0, depth[index]});
    world.sections[1].material.emission.x = index == 3U ? 5.F : 3.F;
    test::set_translation(world.sections[2], {-4.5F, .75F + .25F * x, -2.3F});
    world.lights[1].position.x = x - 1.F;
}
} // namespace tajs::test::route
