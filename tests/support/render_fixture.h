#pragma once

#include "engine/assets/primitive_mesh.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/project/native_project.h"
#include "lab_fixture.h"
#include "assertions.h"
#include "tools/capture/source_model.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace tajs::test {

inline std::shared_ptr<assets::ImageAsset const> texel(std::array<std::uint8_t, 4U> rgba) {
    auto result = std::make_shared<assets::ImageAsset>();
    result->encoded.resize(22U, 0U);
    result->encoded[2U] = 2U;
    result->encoded[12U] = result->encoded[14U] = 1U;
    result->encoded[16U] = 32U;
    result->encoded[17U] = 0x28U;
    result->encoded[18U] = rgba[2U];
    result->encoded[19U] = rgba[1U];
    result->encoded[20U] = rgba[0U];
    result->encoded[21U] = rgba[3U];
    return result;
}

inline scene::RenderWorldSnapshot world() {
    scene::RenderWorldSnapshot world;
    world.lights.push_back({.kind = scene::LightKind::Directional,
                            .properties = {{.color = scene::default_directional_color, .intensity = scene::default_directional_intensity},
                                           {-0.62F, 0.95F, -0.48F}}});
    return world;
}

inline scene::EvaluatedStaticMeshSection section(scene::EntityId id, assets::PrimitiveKind kind = assets::PrimitiveKind::Box) {
    scene::EvaluatedStaticMeshSection section;
    section.id = id;
    section.mesh = assets::primitive_mesh(kind);
    section.authored_outward_normals = true;
    DirectX::XMStoreFloat4x4(&section.transform, DirectX::XMMatrixIdentity());
    return section;
}

inline void set_translation(scene::EvaluatedStaticMeshSection& section, DirectX::XMFLOAT3 translation) {
    section.transform._41 = translation.x;
    section.transform._42 = translation.y;
    section.transform._43 = translation.z;
}

inline void set_scale(scene::EvaluatedStaticMeshSection& section, DirectX::XMFLOAT3 scale) {
    section.transform._11 = scale.x;
    section.transform._22 = scale.y;
    section.transform._33 = scale.z;
}

inline scene::Bounds bounds(const scene::EvaluatedStaticMeshSection& section) {
    return scene::mesh_bounds(*section.mesh, DirectX::XMLoadFloat4x4(&section.transform));
}

inline auto publish(renderer::Renderer& renderer, scene::RenderWorldSnapshot world, bool rays) {
    using namespace DirectX;
    for (auto& light : world.lights) {
        if (light.kind == scene::LightKind::Directional) {
            XMStoreFloat3(&light.properties.direction, XMVector3Normalize(XMLoadFloat3(&light.properties.direction)));
        }
    }
    for (auto& section : world.sections)
        section.bounds = bounds(section);
    if (!world.sections.empty()) {
        world.bounds = world.sections.front().bounds;
        for (const auto& section : world.sections) {
            XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&section.bounds.min)));
            XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&section.bounds.max)));
        }
    }
    return renderer.set_world(std::move(world), rays);
}

inline auto open_source_world(const std::filesystem::path& path) {
    auto level = capture::open_source_model(path);
    return scene::extract_render_world(level.document, level.assets);
}

template <class Tolerance>
void require_close_images(platform::LinearImage const& actual, platform::LinearImage const& expected, unsigned channels,
                          Tolerance tolerance, std::string_view context) {
    require(channels <= 4 && actual.width == expected.width && actual.height == expected.height &&
                actual.pixels.size() == expected.pixels.size() && actual.pixels.size() % 4 == 0,
            "Compared linear images must have identical RGBA dimensions.");
    for (std::size_t offset = 0; offset < actual.pixels.size(); offset += 4) {
        for (unsigned channel = 0; channel < channels; ++channel) {
            float const left = actual.pixels[offset + channel];
            float const right = expected.pixels[offset + channel];
            if (!std::isfinite(left) || !std::isfinite(right) || std::abs(left - right) > tolerance(left, right)) {
                throw std::runtime_error(
                    std::format("{} at pixel {}, channel {}: got {}, expected {}.", context, offset / 4, channel, left, right));
            }
        }
    }
}

} // namespace tajs::test
