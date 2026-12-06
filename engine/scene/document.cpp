#include "engine/scene/document.h"
#include "engine/scene/components.h"
#include "engine/scene/render_settings.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace tajs::scene
    {
    namespace
        {
        using namespace DirectX;
        using Point = XMFLOAT3;

        constexpr EntityId exhausted_entity_id = std::numeric_limits <EntityId>::max();

        bool has_direction(Point direction)
            {
            auto const length_sq = XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&direction)));
            return std::isfinite(length_sq) && length_sq >= 0.000001F;
            }

        std::wstring normalized_extension(std::filesystem::path const & path)
            {
            auto extension = path . extension() . wstring();
            std::ranges::transform(
                                   extension,
                                   extension . begin(),
                                   [](wchar_t const character) { return static_cast <wchar_t>(std::towlower(character)); }
                                  );
            return extension;
            }

        void validate_directional_light(LocalLight const & light)
            {
            if (!has_direction(light . direction))
                {
                throw std::runtime_error("The directional light needs a finite, nonzero direction.");
                }
            auto const & [red, green, blue] = light . color;
            float const  intensity          = light . intensity;
            if (!std::isfinite(intensity) || intensity < 0.0F)
                {
                throw std::runtime_error("Directional light illuminance must be finite and nonnegative.");
                }
            for (auto const channel : {red, green, blue})
                {
                if (!std::isfinite(channel) || channel < 0.0F)
                    {
                    throw std::runtime_error("Directional light RGB must be finite and nonnegative.");
                    }
                }
            float const luminance = rec709_luminance(light . color);
            if (intensity > 0.0F && luminance == 0.0F)
                {
                throw std::runtime_error("A directional light needs a nonzero color at positive illuminance.");
                }
            if (luminance > 0.0F && static_cast <double>(std::max({red, green, blue})) / luminance * intensity >
                std::numeric_limits <float>::max())
                {
                throw std::runtime_error("Directional light radiance exceeds the supported float range.");
                }
            }
        } // namespace

    DirectX::XMVECTOR Camera::forward() const
        {
        float const horizontal = std::cos(pitch);
        return XMVectorSet(std::sin(yaw) * horizontal, std::sin(pitch), std::cos(yaw) * horizontal, 0.0F);
        }

    DirectX::XMMATRIX Camera::view() const
        {
        return XMMatrixLookToLH(XMLoadFloat3(&position), forward(), XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F));
        }

    DirectX::XMMATRIX Camera::projection(float const aspect) const
        {
        float sine{};
        float cosine{};
        XMScalarSinCos(&sine, &cosine, XMConvertToRadians(vertical_fov_degrees * .5F));
        float const height = cosine / sine;
        float const depth  = far_distance_m / (far_distance_m - near_distance_m);
        return XMMatrixSet(
                           height / aspect,
                           0.0F,
                           0.0F,
                           0.0F,
                           0.0F,
                           height,
                           0.0F,
                           0.0F,
                           0.0F,
                           0.0F,
                           depth,
                           1.0F,
                           0.0F,
                           0.0F,
                           -near_distance_m * depth,
                           0.0F
                          );
        }

    void Camera::move(float const forward_distance, float const right_distance, float const up_distance)
        {
        auto const right  = XMVectorSet(std::cos(yaw), 0.0F, -std::sin(yaw), 0.0F);
        auto const offset = forward() * forward_distance + right * right_distance +
                            XMVectorSet(0.0F, up_distance, 0.0F, 0.0F);
        XMStoreFloat3(&position, XMLoadFloat3(&position) + offset);
        }

    void Camera::turn(float const yaw_delta, float const pitch_delta)
        {
        yaw   = std::remainder(yaw + yaw_delta, XM_2PI);
        pitch = std::clamp(pitch + pitch_delta, -1.55F, 1.55F);
        }

    EntityId allocate_entity_id(LevelDocument & document)
        {
        if (document . next_entity_id == 0U || document . next_entity_id == exhausted_entity_id)
            {
            throw std::runtime_error("The scene has exhausted its entity IDs.");
            }
        return document . next_entity_id++;
        }

    void validate_camera_clip(Camera const & camera)
        {
        if (!std::isfinite(camera . near_distance_m) || !std::isfinite(camera . far_distance_m) ||
            camera . near_distance_m < std::numeric_limits <float>::min() || camera . far_distance_m <= camera . near_distance_m)
            {
            throw std::runtime_error("Camera clipping needs a positive near distance and a farther finite far distance.");
            }
        if (!std::isfinite(camera . vertical_fov_degrees) || camera . vertical_fov_degrees <= 1.0F || camera . vertical_fov_degrees >= 179.0F)
            {
            throw std::runtime_error("Camera field of view must be between 1 and 179 degrees.");
            }
        if (auto const depth = camera . far_distance_m / (camera . far_distance_m - camera . near_distance_m);
            !std::isfinite(depth * camera . near_distance_m))
            {
            throw std::runtime_error("The camera clipping range is too large to project.");
            }
        }

    void validate_light(LightKind const kind, LocalLight const & light)
        {
        if (kind == LightKind::Directional)
            {
            validate_directional_light(light);
            return;
            }
        if (!is_local_light(kind))
            {
            throw std::invalid_argument("Unknown light component type.");
            }
        auto const & [red, green, blue] = light . color;
        for (auto const channel : {red, green, blue})
            {
            if (!std::isfinite(channel) || channel < 0.0F || channel > 1.0F)
                {
                throw std::runtime_error("Local light RGB must be between 0 and 1.");
                }
            }
        if (!std::isfinite(light . intensity) || light . intensity < 0.0F || !std::isfinite(light . range) || light . range <= 0.0F)
            {
            throw std::runtime_error("Light intensity must be nonnegative and range must be positive.");
            }
        if (kind == LightKind::Spot)
            {
            if (!has_direction(light . direction))
                {
                throw std::runtime_error("The spotlight needs a finite, nonzero direction.");
                }
            if (!(light . inner_degrees >= 0.0F && light . inner_degrees < light . outer_degrees && light . outer_degrees < 90.0F))
                {
                throw std::runtime_error("Spotlight angles must satisfy 0 <= inner < outer < 90 degrees.");
                }
            }
        }

    void validate_environment(Environment const & environment)
        {
        if (!std::isfinite(environment . strength) || environment . strength < 0.0F)
            {
            throw std::runtime_error("Environment strength must be finite and nonnegative.");
            }
        if (!std::isfinite(environment . yaw_degrees))
            {
            throw std::runtime_error("Environment yaw must be finite.");
            }
        }

    bool is_gltf(std::filesystem::path const & path)
        {
        auto const extension = normalized_extension(path);
        return extension == L".gltf" || extension == L".glb";
        }

    LevelDocument create_default_level(Camera camera)
        {
        LevelDocument document;
        SceneObject   camera_entity;
        camera_entity . id                  = allocate_entity_id(document);
        camera_entity . name                = "Camera";
        camera_entity . position            = camera . position;
        camera . position                   = {};
        camera_entity . components . camera = camera;
        document . active_camera            = camera_entity . id;
        document . objects . push_back(std::move(camera_entity));

        SceneObject sun_entity;
        sun_entity . id                 = allocate_entity_id(document);
        sun_entity . name               = "Directional Light";
        sun_entity . components . light = LightComponent{
                .kind = LightKind::Directional,
                .properties = {
                .color     = default_directional_color,
                .intensity = default_directional_intensity,
                .direction = {0.62F, -0.95F, 0.48F}
                }
                };
        document . active_sun = sun_entity . id;
        document . objects . push_back(std::move(sun_entity));
        return document;
        }

    SceneTransforms validate_scene_metadata(LevelDocument const & document)
        {
        validate_components(document);
        std::unordered_set <EntityId> ids;
        for (auto const & object : document . objects)
            {
            if (object . id == 0U || object . id >= document . next_entity_id || !ids . insert(object . id) . second)
                {
                throw std::runtime_error("Entity IDs must be unique, positive, and less than the next entity ID.");
                }
            }
        if (document . next_entity_id == 0U)
            {
            throw std::runtime_error("Expected a positive next entity ID.");
            }
        validate_render_settings(document . render_settings);
        return SceneTransforms(document);
        }
    } // namespace tajs::scene
