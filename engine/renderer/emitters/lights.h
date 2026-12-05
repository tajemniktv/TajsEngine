#pragma once

#include "engine/scene/evaluated_world.h"

namespace tajs::renderer {

struct AnalyticLight {
    DirectX::XMFLOAT3 position{};
    float range = 0;
    DirectX::XMFLOAT3 direction{};
    float outer_cosine = 0;
    DirectX::XMFLOAT3 radiance{};
    float inner_cosine = 0;
    std::uint32_t kind = 0;
    std::uint32_t shadows = 0;
    std::uint32_t shadow_slice = 0;
    std::uint32_t padding = 0;
};

std::vector<AnalyticLight> build_lights(const scene::EvaluatedWorld &world);
// Compatibility adapters for document-based callers.
std::vector<AnalyticLight> build_lights(const scene::SceneDocument &document);
std::vector<AnalyticLight> build_lights(const scene::SceneDocument &document, const scene::SceneTransforms &transforms);

} // namespace tajs::renderer
