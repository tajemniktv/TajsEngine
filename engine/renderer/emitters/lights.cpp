#include "engine/renderer/emitters/lights.h"
#include <algorithm>
#include <cmath>

namespace tajs::renderer {
using namespace DirectX;

namespace {
XMFLOAT3 photometric_rgb(XMFLOAT3 const& color, float const magnitude) {
    // Scene RGB is linear Rec.709. Normalize hue to unit luminance so the
    // authored lux or candela does not change when the emitter is tinted.
    float const maximum = std::max({color.x, color.y, color.z});
    if (maximum <= 0.0F || magnitude == 0.0F) {
        return {};
    }
    XMFLOAT3 const hue{color.x / maximum, color.y / maximum, color.z / maximum};
    float const    luminance = scene::rec709_luminance(hue);
    float const    scale = magnitude / luminance;
    return {hue.x * scale, hue.y * scale, hue.z * scale};
}
} // namespace

std::vector<AnalyticLight> build_lights(scene::RenderWorldSnapshot const& world) {
    std::vector<AnalyticLight> lights;
    lights.reserve(world.lights.size());
    for (auto const& evaluated : world.lights) {
        auto const& source = evaluated.properties;
        auto&       light = lights.emplace_back();
        light.position = evaluated.position;
        light.range = evaluated.kind == scene::LightKind::Directional ? 0.0F : source.range;
        light.radiance = photometric_rgb(source.color, source.intensity);
        light.shadows = source.shadows ? 1U : 0U;
        light.kind = evaluated.kind == scene::LightKind::Directional ? 0U : evaluated.kind == scene::LightKind::Spot ? 2U : 1U;
        if (light.kind == 0U || light.kind == 2U) {
            light.direction = source.direction;
        }
        if (light.kind == 2U) {
            light.outer_cosine = std::cos(XMConvertToRadians(source.outer_degrees));
            light.inner_cosine = std::cos(XMConvertToRadians(source.inner_degrees));
        }
    }
    return lights;
}

static_assert(sizeof(AnalyticLight) == 64U);
} // namespace tajs::renderer
