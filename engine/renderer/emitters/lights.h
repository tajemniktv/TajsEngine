#pragma once

#include "engine/scene/render_world.h"

namespace tajs::renderer {
struct AnalyticLight {
    DirectX::XMFLOAT3 position{};
    float             range = 0;
    DirectX::XMFLOAT3 direction{};
    float             outer_cosine = 0;
    DirectX::XMFLOAT3 radiance{};
    float             inner_cosine = 0;
    std::uint32_t     kind = 0;
    std::uint32_t     shadows = 0;
    std::uint32_t     shadow_slice = 0;
    std::uint32_t     area_samples = 0;
};

DirectX::XMFLOAT3 photometric_rgb(DirectX::XMFLOAT3 const& color, float magnitude);
std::vector<AnalyticLight> build_lights(scene::RenderWorldSnapshot const& world);
} // namespace tajs::renderer
