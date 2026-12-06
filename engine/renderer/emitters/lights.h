#pragma once

#include "engine/scene/evaluated_world.h"

namespace tajs::renderer
    {
    struct AnalyticLight
        {
        DirectX::XMFLOAT3 position{};
        float             range = 0;
        DirectX::XMFLOAT3 direction{};
        float             outer_cosine = 0;
        DirectX::XMFLOAT3 radiance{};
        float             inner_cosine = 0;
        std::uint32_t     kind         = 0;
        std::uint32_t     shadows      = 0;
        std::uint32_t     shadow_slice = 0;
        std::uint32_t     padding      = 0;
        };

    std::vector <AnalyticLight> build_lights(scene::EvaluatedWorld const & world);
    } // namespace tajs::renderer
