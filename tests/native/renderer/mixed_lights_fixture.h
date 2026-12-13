#pragma once

#include "tests/native/renderer/direct_light_fixture.h"

namespace tajs::test::mixed {
inline scene::RenderWorldSnapshot two_rooms() {
    using namespace DirectX;
    scene::RenderWorldSnapshot world;
    world.environment.strength = 0;
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 6.F;
    world.camera.orthographic_height_m = 3.75F;

    auto plane = [&](scene::EntityId id, XMFLOAT3 center, float w, float h, float angle) -> auto& {
        auto& surface = world.sections.emplace_back(test::direct_light::square(id, false));
        XMStoreFloat4x4(&surface.transform,
                        XMMatrixScaling(w, h, 1.F) * XMMatrixRotationY(angle) * XMMatrixTranslationFromVector(XMLoadFloat3(&center)));
        surface.material.base_color = {.8F, .8F, .8F};
        return surface;
    };
    // Two disjoint regions. A front-facing receiver on the left and a
    // 45-degree mirror on the right, looking through a doorway along +X.
    plane(1, {-1.5F, 0, 0}, 3.F, 3.8F, 0);
    auto& mirror = plane(2, {1.5F, 0, 0}, 4.24F, 3.8F, -XM_PIDIV4);
    mirror.material.specular_factor = 1.F;
    mirror.material.metallic = 1.F;
    mirror.material.roughness = .015F;
    plane(3, {6, 0, 0}, 4.4F, 4.2F, XM_PIDIV2);
    auto& lamp = plane(4, {5, .95F, -.85F}, .28F, .28F, -XM_PIDIV2);
    lamp.material.emission = {80.F, 16.F, 4.F};
    for (float side : {-1.F, 1.F}) {
        auto& jamb = plane(side < 0 ? 5 : 6, {3.8F, 0, side * 1.65F}, 1.F, 4.2F, XM_PIDIV2);
        jamb.material.double_sided = true;
    }
    auto& screen = plane(7, {5.5F, .48F, -.48F}, 1.2F, 1.3F, XM_PIDIV2);
    screen.material.double_sided = true;
    auto mesh = std::make_shared<assets::MeshAsset>(*screen.mesh);
    for (auto& v : mesh->vertices) {
        v.uv = {v.position.x + .5F, v.position.y + .5F};
    }
    screen.mesh = std::move(mesh);
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded.resize(18U + 4U * 4U * 4U);
    image->encoded[2] = 2;
    image->encoded[12] = image->encoded[14] = 4;
    image->encoded[16] = 32;
    image->encoded[17] = 0x28;
    for (unsigned i = 0; i < 16; ++i) {
        auto* pixel = image->encoded.data() + 18U + 4U * i;
        pixel[0] = pixel[1] = pixel[2] = 180;
        pixel[3] = ((i / 4U + i) % 2U) == 0 ? 255 : 0;
    }
    screen.material.base_color_texture.image = std::move(image);
    screen.material.alpha_cutoff = .5F;

    // Mix a dense overlap, a sparse receiver, a second bank outside the
    // primary view and disjoint ranges. All can be selected by the global arm.
    auto light = [&](XMFLOAT3 position, float range, float intensity) {
        scene::EvaluatedLight row;
        row.entity = world.lights.size() + 10U;
        row.kind = scene::LightKind::Point;
        row.position = position;
        row.properties.intensity = intensity;
        row.properties.range = range;
        row.properties.shadows = true;
        row.properties.color = {1.F, .82F, .65F};
        world.lights.push_back(row);
    };
    for (unsigned i = 0; i < 20; ++i) {
        light({-1.6F + .065F * float(i % 5U), .9F + .06F * float(i / 5U), -.62F}, 1.12F, .15F);
    }
    for (unsigned i = 0; i < 8; ++i) {
        light({-2.7F + .8F * float(i % 4U), -1.4F + 1.1F * float(i / 4U), -.85F}, 1.8F, .6F);
        light({5.2F, -1.F + 2.F * float(i / 4U), -1.5F + float(i % 4U)}, 1.95F, .6F);
    }
    for (unsigned i = 0; i < 60; ++i) {
        light({12.F + float(i % 10U), float(i / 10U), -2.F}, 1.5F, 1.F);
    }
    return world;
}
} // namespace tajs::test::mixed
