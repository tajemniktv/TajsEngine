#pragma once
#include "engine/core/image_pixels.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/scene/components.h"

#include <cmath>
#include <span>

namespace tajs::renderer {
// Exposure is applied at display time. Native HDR targets and the FSR
// dispatch use an identity scene pre-exposure multiplier.
inline void transform_radiance_output(Output output, std::span<float> pixels) {
    for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
        auto* p = pixels.data() + i;
        if (output == Output::InvalidValues) {
            bool nan = false, inf = false;
            for (unsigned c = 0; c < 3; ++c) {
                nan |= std::isnan(p[c]);
                inf |= std::isinf(p[c]);
            }
            p[0] = nan ? 1.F : 0.F;
            p[1] = inf ? 1.F : 0.F;
            p[2] = 0.F;
        } else if (output == Output::SceneLuminance) {
            p[0] = p[1] = p[2] = .2126F * p[0] + .7152F * p[1] + .0722F * p[2];
        } else if (output == Output::PreExposure) {
            p[0] = p[1] = p[2] = 1.F;
        }
        p[3] = 1.F;
    }
}

inline void transform_trace_output(Output output, core::LinearImage& image, FrameOptions const& options, scene::Camera const& camera,
                                   DirectX::XMFLOAT4X4 const& inverse) {
    using namespace DirectX;
    auto matrix = XMLoadFloat4x4(&inverse);
    auto eye = XMLoadFloat3(&camera.position);
    for (unsigned y = 0; y < image.height; ++y)
        for (unsigned x = 0; x < image.width; ++x) {
            auto*      p = image.pixels.data() + (std::size_t(y) * image.width + x) * 4;
            bool const hit = p[0] >= 0.F && p[0] < 1.F;
            float      value = 0.F;
            if (hit && output == Output::TraceType)
                value = options.software_primary() ? 3.F : options.visibility_buffer() ? 2.F : 1.F;
            else if (hit) {
                auto point = XMVectorSet(2.F * (float(x) + .5F) / float(image.width) - 1.F,
                                         1.F - 2.F * (float(y) + .5F) / float(image.height), p[0], 1.F);
                auto world = XMVector3TransformCoord(point, matrix);
                auto origin = camera.projection_kind == scene::CameraProjection::Orthographic
                                  ? XMVector3TransformCoord(XMVectorSetZ(point, 0.F), matrix)
                                  : eye;
                value = XMVectorGetX(XMVector3Length(XMVectorSubtract(world, origin)));
            }
            p[0] = p[1] = p[2] = value;
            p[3] = hit ? 1.F : 0.F;
        }
}
} // namespace tajs::renderer
