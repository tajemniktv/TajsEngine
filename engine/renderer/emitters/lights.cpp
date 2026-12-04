#include "engine/renderer/emitters/lights.h"

#include <algorithm>
#include <cmath>

namespace tajs::renderer {
using namespace DirectX;

namespace {

XMFLOAT3 photometric_rgb(const XMFLOAT3 &color, float magnitude) {
    // Scene RGB is linear Rec.709. Normalize hue to unit luminance so the
    // authored lux or candela does not change when the emitter is tinted.
    const float maximum = std::max({color.x, color.y, color.z});
    if (maximum <= 0 || magnitude == 0) {
        return {};
    }
    const XMFLOAT3 hue{color.x / maximum, color.y / maximum, color.z / maximum};
    const float luminance = scene::rec709_luminance(hue);
    const float scale = magnitude / luminance;
    return {hue.x * scale, hue.y * scale, hue.z * scale};
}

} // namespace

std::vector<AnalyticLight> build_lights(const scene::SceneDocument &document) {
    scene::validate_directional_light(document);
    std::vector<AnalyticLight> lights(1);
    auto &sun = lights.front();
    XMStoreFloat3(&sun.direction, XMVector3Normalize(XMLoadFloat3(&document.direction_to_light)));
    sun.radiance = photometric_rgb(document.directional_color, document.directional_intensity);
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
        light.radiance = photometric_rgb(source.color, source.intensity);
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
