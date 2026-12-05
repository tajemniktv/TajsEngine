#include "engine/scene/document.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace tajs::scene {
namespace {
using namespace DirectX;
using Point = XMFLOAT3;

constexpr EntityId exhausted_entity_id = std::numeric_limits<EntityId>::max();

struct RenderNumber {
    std::string_view name;
    float RenderSettings::*member;
    float minimum;
    float maximum;
};

constexpr RenderNumber render_numbers[] = {
    {"exposure_ev", &RenderSettings::exposure_ev, RenderSettings::min_exposure_ev, RenderSettings::max_exposure_ev},
    {"ao_radius", &RenderSettings::ao_radius, RenderSettings::min_ao_radius, RenderSettings::max_ao_radius},
    {"ao_intensity", &RenderSettings::ao_intensity, RenderSettings::min_ao_intensity, RenderSettings::max_ao_intensity},
    {"reflection_range", &RenderSettings::reflection_range,
     RenderSettings::min_reflection_range, RenderSettings::max_reflection_range},
    {"reflection_strength", &RenderSettings::reflection_strength,
     RenderSettings::min_reflection_strength, RenderSettings::max_reflection_strength},
    {"shadow_filter_scale", &RenderSettings::shadow_filter_scale,
     RenderSettings::min_shadow_filter_scale, RenderSettings::max_shadow_filter_scale},
    {"probe_spacing", &RenderSettings::probe_spacing, RenderSettings::min_probe_spacing, RenderSettings::max_probe_spacing},
    {"probe_radius", &RenderSettings::probe_radius, RenderSettings::min_probe_radius, RenderSettings::max_probe_radius},
    {"probe_strength", &RenderSettings::probe_strength, RenderSettings::min_probe_strength, RenderSettings::max_probe_strength}
};

bool has_direction(Point direction) {
    const auto length_sq = XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&direction)));
    return std::isfinite(length_sq) && length_sq >= 0.000001f;
}

void validate_render_number(const RenderNumber &number, float value) {
    if (!std::isfinite(value) || value < number.minimum || value > number.maximum) {
        throw std::runtime_error(std::format("{} must be between {} and {}.", number.name, number.minimum, number.maximum));
    }
}

std::wstring normalized_extension(const std::filesystem::path &path) {
    auto extension = path.extension().wstring();
    std::ranges::transform(extension, extension.begin(),
                           [](wchar_t character) { return static_cast<wchar_t>(std::towlower(character)); });
    return extension;
}

void validate_directional_light(const LocalLight &light) {
    if (!has_direction(light.direction)) {
        throw std::runtime_error("The directional light needs a finite, nonzero direction.");
    }
    const auto &[red, green, blue] = light.color;
    const float intensity = light.intensity;
    if (!std::isfinite(intensity) || intensity < 0) {
        throw std::runtime_error("Directional light illuminance must be finite and nonnegative.");
    }
    for (const auto channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0) {
            throw std::runtime_error("Directional light RGB must be finite and nonnegative.");
        }
    }
    const float luminance = rec709_luminance(light.color);
    if (intensity > 0 && luminance == 0) {
        throw std::runtime_error("A directional light needs a nonzero color at positive illuminance.");
    }
    if (luminance > 0 && static_cast<double>(std::max({red, green, blue})) / luminance * intensity >
        std::numeric_limits<float>::max()) {
        throw std::runtime_error("Directional light radiance exceeds the supported float range.");
    }
}

} // namespace

DirectX::XMVECTOR Camera::forward() const {
    const float horizontal = std::cos(pitch);
    return XMVectorSet(std::sin(yaw) * horizontal, std::sin(pitch), std::cos(yaw) * horizontal, 0);
}

DirectX::XMMATRIX Camera::view() const {
    return XMMatrixLookToLH(XMLoadFloat3(&position), forward(), XMVectorSet(0, 1, 0, 0));
}

DirectX::XMMATRIX Camera::projection(float aspect) const {
    float sine, cosine;
    XMScalarSinCos(&sine, &cosine, XMConvertToRadians(vertical_fov_degrees * .5f));
    const float height = cosine / sine;
    const float depth = far_distance_m / (far_distance_m - near_distance_m);
    return XMMatrixSet(height / aspect, 0, 0, 0,
                       0, height, 0, 0,
                       0, 0, depth, 1,
                       0, 0, -near_distance_m * depth, 0);
}

void Camera::move(float forward_distance, float right_distance, float up_distance) {
    const auto right = XMVectorSet(std::cos(yaw), 0, -std::sin(yaw), 0);
    const auto offset = forward() * forward_distance + right * right_distance +
                        XMVectorSet(0, up_distance, 0, 0);
    XMStoreFloat3(&position, XMLoadFloat3(&position) + offset);
}

void Camera::turn(float yaw_delta, float pitch_delta) {
    yaw = std::remainder(yaw + yaw_delta, XM_2PI);
    pitch = std::clamp(pitch + pitch_delta, -1.55f, 1.55f);
}

EntityId allocate_entity_id(SceneDocument &document) {
    if (document.next_entity_id == 0 || document.next_entity_id == exhausted_entity_id) {
        throw std::runtime_error("The scene has exhausted its entity IDs.");
    }
    return document.next_entity_id++;
}

void validate_camera_clip(const Camera &camera) {
    if (!std::isfinite(camera.near_distance_m) || !std::isfinite(camera.far_distance_m) ||
        camera.near_distance_m < std::numeric_limits<float>::min() || camera.far_distance_m <= camera.near_distance_m) {
        throw std::runtime_error("Camera clipping needs a positive near distance and a farther finite far distance.");
    }
    if (!std::isfinite(camera.vertical_fov_degrees) || camera.vertical_fov_degrees <= 1 || camera.vertical_fov_degrees >= 179) {
        throw std::runtime_error("Camera field of view must be between 1 and 179 degrees.");
    }
    const auto depth = camera.far_distance_m / (camera.far_distance_m - camera.near_distance_m);
    if (!std::isfinite(depth * camera.near_distance_m)) {
        throw std::runtime_error("The camera clipping range is too large to project.");
    }
}

void validate_light(LightKind kind, const LocalLight &light) {
    if (kind == LightKind::Directional) {
        validate_directional_light(light);
        return;
    }
    if (!is_local_light(kind)) throw std::invalid_argument("Unknown light component type.");
    const auto &[red, green, blue] = light.color;
    for (const auto channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0 || channel > 1) {
            throw std::runtime_error("Local light RGB must be between 0 and 1.");
        }
    }
    if (!std::isfinite(light.intensity) || light.intensity < 0 || !std::isfinite(light.range) || light.range <= 0) {
        throw std::runtime_error("Light intensity must be nonnegative and range must be positive.");
    }
    if (kind == LightKind::Spot) {
        if (!has_direction(light.direction)) {
            throw std::runtime_error("The spotlight needs a finite, nonzero direction.");
        }
        if (!(light.inner_degrees >= 0 && light.inner_degrees < light.outer_degrees && light.outer_degrees < 90)) {
            throw std::runtime_error("Spotlight angles must satisfy 0 <= inner < outer < 90 degrees.");
        }
    }
}

void validate_environment(const Environment &environment) {
    if (!std::isfinite(environment.strength) || environment.strength < 0) {
        throw std::runtime_error("Environment strength must be finite and nonnegative.");
    }
    if (!std::isfinite(environment.yaw_degrees)) {
        throw std::runtime_error("Environment yaw must be finite.");
    }
}

bool is_gltf(const std::filesystem::path &path) {
    const auto extension = normalized_extension(path);
    return extension == L".gltf" || extension == L".glb";
}

SceneDocument create_default_level(Camera camera) {
    SceneDocument document;
    SceneObject camera_entity;
    camera_entity.id = allocate_entity_id(document);
    camera_entity.name = "Camera";
    camera_entity.position = camera.position;
    camera.position = {};
    camera_entity.components.camera = camera;
    document.active_camera = camera_entity.id;
    document.objects.push_back(std::move(camera_entity));

    SceneObject sun_entity;
    sun_entity.id = allocate_entity_id(document);
    sun_entity.name = "Directional Light";
    sun_entity.components.light = LightComponent{LightKind::Directional,
        {.color = default_directional_color, .intensity = default_directional_intensity,
         .direction = {0.62f, -0.95f, 0.48f}}};
    document.active_sun = sun_entity.id;
    document.objects.push_back(std::move(sun_entity));
    return document;
}

SceneTransforms validate_scene_metadata(const SceneDocument &document) {
    validate_components(document);
    std::unordered_set<EntityId> ids;
    for (const auto &object : document.objects) {
        if (!object.id || object.id >= document.next_entity_id || !ids.insert(object.id).second) {
            throw std::runtime_error("Entity IDs must be unique, positive, and less than the next entity ID.");
        }
    }
    if (document.next_entity_id == 0) {
        throw std::runtime_error("Expected a positive next entity ID.");
    }
    if (document.render_settings.shadow_technique > RenderSettings::max_shadow_technique) {
        throw std::runtime_error("Shadow technique must be between 0 and 3.");
    }
    if (document.render_settings.reference_samples == 0 ||
        document.render_settings.reference_samples > RenderSettings::max_reference_samples ||
        document.render_settings.reference_bounces == 0 ||
        document.render_settings.reference_bounces > RenderSettings::max_reference_bounces) {
        throw std::runtime_error("Path reference settings are outside their supported ranges.");
    }
    for (const auto &number : render_numbers) {
        validate_render_number(number, document.render_settings.*number.member);
    }
    return SceneTransforms(document);
}

} // namespace tajs::scene
