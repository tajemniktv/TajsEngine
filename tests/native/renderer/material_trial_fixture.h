#pragma once

#include "engine/platform/image.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <cstdint>
#include <memory>

namespace tajs::test::material_trial {
using Texel = std::array<std::uint8_t, 4>;

inline auto texture(unsigned side, auto sample) {
    platform::RgbaImage image{side, side, {}};
    image.pixels.reserve(side * side * 4U);
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side; ++x) {
            auto const rgba = sample(x, y);
            image.pixels.insert(image.pixels.end(), rgba.begin(), rgba.end());
        }
    }
    return std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(image)});
}

inline scene::RenderWorldSnapshot world() {
    using namespace DirectX;
    auto result = test::world();
    result.camera.position = {0, 0, -4};
    result.camera.far_distance_m = 30.F;
    result.lights.front().properties.intensity = 3.F;
    auto const box = [&](scene::EntityId id, XMFLOAT3 center, XMFLOAT3 size) -> assets::SurfaceMaterial& {
        auto& section = result.sections.emplace_back(test::section(id));
        test::set_scale(section, size);
        test::set_translation(section, center);
        return section.material;
    };

    // Open ceiling and front admit the directional light.
    box(1, {0, -1.65F, 0}, {7, .1F, 6}).roughness = .18F;
    box(2, {0, 0, 3.05F}, {7, 3.2F, .1F});
    box(3, {-3.55F, 0, 0}, {.1F, 3.2F, 6}).base_color = {.55F, .18F, .12F};
    box(4, {3.55F, 0, 0}, {.1F, 3.2F, 6}).base_color = {.12F, .3F, .55F};
    auto& mirror = box(5, {-1.35F, 0, 2.9F}, {4, 3, .08F});
    mirror.base_color = {.92F, .92F, .92F};
    mirror.metallic = 1.F;
    mirror.roughness = 0.F;

    auto const normals =
        texture(64, [](unsigned x, unsigned y) { return ((x ^ y) & 4U) ? Texel{204, 128, 230, 255} : Texel{51, 128, 230, 255}; });
    auto& paint = box(6, {.42F, 0, .35F}, {1.38F, 2.8F, .18F});
    paint.normal_texture.image = normals;
    paint.roughness = .26F;
    // Keep this opaque sRGB binding independent of every pinned interpretation.
    paint.base_color_texture.image =
        texture(256, [](unsigned x, unsigned y) { return ((x ^ y) & 8U) ? Texel{220, 160, 90, 255} : Texel{176, 120, 55, 255}; });
    auto& glass = box(7, {1.98F, .74F, .45F}, {1.5F, 1.3F, .15F});
    glass.normal_texture.image = normals;
    glass.transmission = .85F;
    glass.roughness = .12F;
    auto& coated = box(8, {1.98F, -.74F, .45F}, {1.5F, 1.3F, .15F});
    coated.normal_texture.image = normals;
    coated.coat = .8F;
    coated.coat_roughness = .15F;
    coated.base_color = {.08F, .22F, .55F};

    auto const leaves = texture(64, [](unsigned x, unsigned y) {
        int const u = static_cast<int>(x % 16U) - 8;
        int const v = static_cast<int>(y % 16U) - 8;
        return u * u + (v - u) * (v - u) < 33 ? Texel{128, 225, 85, 255} : Texel{128, 225, 85, 0};
    });
    // Single planes avoid a second coverage decision on the back of a thin box.
    for (unsigned i = 0; i < 3U; ++i) {
        auto& card = result.sections.emplace_back(test::section(9U + i, assets::PrimitiveKind::Plane));
        XMStoreFloat4x4(&card.transform, XMMatrixScaling(1.85F, 1.F, 2.4F) * XMMatrixRotationX(-XM_PIDIV2));
        test::set_translation(card, {-1.45F, -.2F, -.48F + .44F * static_cast<float>(i)});
        card.material.base_color_texture.image = leaves;
        card.material.base_color_texture.transform.offset = {.08F * static_cast<float>(i), 0};
        card.material.alpha_cutoff = .5F;
        if (i == 1U)
            card.material.emission = {.25F, .85F, .12F};
    }
    // Interactive publication bypasses test::publish and consumes these bounds directly.
    for (auto& section : result.sections)
        section.bounds = test::bounds(section);
    result.bounds = result.sections.front().bounds;
    for (auto const& section : result.sections) {
        XMStoreFloat3(&result.bounds.min, XMVectorMin(XMLoadFloat3(&result.bounds.min), XMLoadFloat3(&section.bounds.min)));
        XMStoreFloat3(&result.bounds.max, XMVectorMax(XMLoadFloat3(&result.bounds.max), XMLoadFloat3(&section.bounds.max)));
    }
    result.lights.front().properties.direction = {-.48F, .64F, -.6F};
    return result;
}
} // namespace tajs::test::material_trial
