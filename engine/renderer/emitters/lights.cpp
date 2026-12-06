#include "engine/renderer/emitters/lights.h"
#include <algorithm>
#include <cmath>

namespace tajs::renderer
    {
    using namespace DirectX;

    namespace
        {
        XMFLOAT3 photometric_rgb(XMFLOAT3 const & color, float const magnitude)
            {
            // Scene RGB is linear Rec.709. Normalize hue to unit luminance so the
            // authored lux or candela does not change when the emitter is tinted.
            float const maximum = std::max({color . x, color . y, color . z});
            if (maximum <= 0.0F || magnitude == 0.0F)
                {
                return {};
                }
            XMFLOAT3 const hue{color . x / maximum, color . y / maximum, color . z / maximum};
            float const    luminance = scene::rec709_luminance(hue);
            float const    scale     = magnitude / luminance;
            return {hue . x * scale, hue . y * scale, hue . z * scale};
            }
        } // namespace

    std::vector <AnalyticLight> build_lights(scene::EvaluatedWorld const & world)
        {
        std::vector <AnalyticLight> lights;
        lights . reserve(1U + world . local_lights . size());
        auto &       sun         = lights . emplace_back();
        auto const & directional = world . sun;
        sun . direction          = directional . direction_to_light;
        sun . radiance           = photometric_rgb(directional . color, directional . illuminance);
        sun . shadows            = directional . shadows ? 1U : 0U;

        for (auto const & evaluated : world . local_lights)
            {
            auto const & source = evaluated . properties;
            auto &       light  = lights . emplace_back();
            light . position    = evaluated . position;
            light . range       = source . range;
            light . radiance    = photometric_rgb(source . color, source . intensity);
            light . shadows     = source . shadows ? 1U : 0U;
            light . kind        = evaluated . kind == scene::LightKind::Spot ? 2U : 1U;
            if (light . kind == 2U)
                {
                light . direction    = source . direction;
                light . outer_cosine = std::cos(XMConvertToRadians(source . outer_degrees));
                light . inner_cosine = std::cos(XMConvertToRadians(source . inner_degrees));
                }
            }
        return lights;
        }

    static_assert(sizeof(AnalyticLight) == 64U);
    } // namespace tajs::renderer
