#include "engine/renderer/emitters/lights.h"

#include <cmath>

namespace tajs::renderer {
using namespace DirectX;

std::vector<AnalyticLight> build_lights(const scene::SceneDocument &document) {
    scene::validate_directional_light(document);
    std::vector<AnalyticLight> lights(1);
    auto &sun = lights.front();
    XMStoreFloat3(&sun.direction, XMVector3Normalize(XMLoadFloat3(&document.direction_to_light)));
    XMStoreFloat3(&sun.radiance, XMLoadFloat3(&document.directional_color) * document.directional_intensity);
    sun.shadows = 1;

    for (const auto &object : document.objects) {
        if (!scene::is_local_light(object.shape)) {
            continue;
        }
        const auto &source = object.light;
        scene::validate_local_light(object.shape, source);
        auto &light = lights.emplace_back();
        light.position = object.position;
        light.range = source.range;
        XMStoreFloat3(&light.radiance, XMLoadFloat3(&source.color) * source.intensity);
        light.shadows = source.shadows ? 1U : 0U;
        light.kind = object.shape == scene::Shape::SpotLight ? 2U : 1U;
        if (light.kind == 2U) {
            XMStoreFloat3(&light.direction, XMVector3Normalize(XMLoadFloat3(&source.direction)));
            light.outer_cosine = std::cos(XMConvertToRadians(source.outer_degrees));
            light.inner_cosine = std::cos(XMConvertToRadians(source.inner_degrees));
        }
    }
    return lights;
}

static_assert(sizeof(AnalyticLight) == 64);

} // namespace tajs::renderer
