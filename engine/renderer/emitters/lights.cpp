#include "engine/renderer/emitters/lights.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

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
    return build_lights(document, scene::SceneTransforms(document));
}

std::vector<AnalyticLight> build_lights(const scene::SceneDocument &document, const scene::SceneTransforms &transforms) {
    scene::validate_directional_light(document);
    std::vector<AnalyticLight> lights(1);
    auto &sun = lights.front();
    const auto directional = scene::evaluate_scene_sun(document, transforms);
    XMStoreFloat3(&sun.direction, XMVector3Normalize(XMLoadFloat3(&directional.direction_to_light)));
    sun.radiance = photometric_rgb(directional.color, directional.illuminance);
    sun.shadows = directional.shadows ? 1U : 0U;

    for (std::size_t index = 0; index < document.objects.size(); ++index) {
        const auto &object = document.objects[index];
        const auto &component = object.components.light;
        const auto shape = !component ? object.shape : component->kind == scene::LightKind::Point ? scene::Shape::PointLight :
                           component->kind == scene::LightKind::Spot ? scene::Shape::SpotLight : scene::Shape::Group;
        if (!scene::is_local_light(shape)) {
            continue;
        }
        const auto &source = component ? component->properties : object.light;
        scene::validate_local_light(shape, source);
        auto &light = lights.emplace_back();
        light.position = transforms.position(index);
        light.range = source.range;
        light.radiance = photometric_rgb(source.color, source.intensity);
        light.shadows = source.shadows ? 1U : 0U;
        light.kind = shape == scene::Shape::SpotLight ? 2U : 1U;
        if (light.kind == 2U) {
            const auto local_direction = XMVector3Normalize(XMLoadFloat3(&source.direction));
            const auto transformed = XMVector3TransformNormal(local_direction, transforms.world(index));
            const auto absolute = XMVectorAbs(transformed);
            const float maximum = std::max({XMVectorGetX(absolute), XMVectorGetY(absolute), XMVectorGetZ(absolute)});
            if (!std::isfinite(maximum) || maximum == 0) {
                throw std::invalid_argument("A spotlight's world direction must be finite and nonzero.");
            }
            XMStoreFloat3(&light.direction, XMVector3Normalize(transformed / maximum));
            light.outer_cosine = std::cos(XMConvertToRadians(source.outer_degrees));
            light.inner_cosine = std::cos(XMConvertToRadians(source.inner_degrees));
        }
    }
    return lights;
}

static_assert(sizeof(AnalyticLight) == 64);

} // namespace tajs::renderer
