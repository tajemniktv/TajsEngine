#include "engine/renderer/shadows/directional_cascades.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace DirectX;
using namespace tajs;

void require(bool value, char const* message) {
    if (!value) {
        throw std::runtime_error(message);
    }
}

void coverage(float scale, float aspect) {
    scene::Camera camera{.position = {4 * scale, 3 * scale, -7 * scale},
                         .yaw = 0.42F,
                         .pitch = -0.18F,
                         .near_distance_m = 0.05F * scale,
                         .far_distance_m = 250 * scale};
    scene::Bounds bounds{.min = {-50 * scale, -10 * scale, -60 * scale}, .max = {45 * scale, 70 * scale, 75 * scale}};
    auto const    plan = renderer::plan_directional_cascades(camera, aspect, bounds, {0.4F, 0.8F, -0.2F});
    auto const    inverse_view = XMMatrixInverse(nullptr, camera.view());
    auto const    slope = std::tan(XMConvertToRadians(camera.vertical_fov_degrees) * 0.5F);
    float         previous = camera.near_distance_m;
    for (auto const& cascade : plan) {
        require(cascade.distances.x == previous && cascade.distances.y > previous, "Cascade splits must cover the full camera range.");
        require(cascade.distances.z > 0 && cascade.distances.w > 0, "Cascade metric data must stay positive.");
        auto const matrix = XMLoadFloat4x4(&cascade.view_projection);
        for (float distance : {cascade.distances.x, cascade.distances.y}) {
            for (float x : {-1.0F, 1.0F}) {
                for (float y : {-1.0F, 1.0F}) {
                    auto const point = XMVectorSet(x * slope * distance * aspect, y * slope * distance, distance, 1);
                    XMFLOAT3   clip{};
                    XMStoreFloat3(&clip, XMVector3TransformCoord(XMVector3TransformCoord(point, inverse_view), matrix));
                    require(std::abs(clip.x) < 1.001F && std::abs(clip.y) < 1.001F && clip.z >= -0.001F && clip.z <= 1.001F,
                            "Every camera-slice corner must remain inside its cascade, including the snapped guard band.");
                }
            }
        }
        for (unsigned corner = 0; corner < 8; ++corner) {
            auto const  point = XMVectorSet((corner & 1U) ? bounds.max.x : bounds.min.x, (corner & 2U) ? bounds.max.y : bounds.min.y,
                                            (corner & 4U) ? bounds.max.z : bounds.min.z, 1);
            float const depth = XMVectorGetZ(XMVector3TransformCoord(point, matrix));
            require(depth >= -0.001F && depth <= 1.001F, "Off-camera casters must not be clipped from the light's depth range.");
        }
        previous = cascade.distances.y;
    }
    require(previous == camera.far_distance_m, "The final cascade must reach the far plane.");
}

void stability_and_rejection() {
    scene::Camera       camera{.position = {0, 2, 0}};
    scene::Bounds const bounds{.min = {-1000, -1000, -1000}, .max = {1000, 1000, 1000}};
    auto const          first = renderer::plan_directional_cascades(camera, 1.5F, bounds, {0, 1, 0});
    camera.position.x += first[0].distances.z * 0.05F;
    auto const moved = renderer::plan_directional_cascades(camera, 1.5F, bounds, {0, 1, 0});
    require(std::memcmp(&first[0].view_projection, &moved[0].view_projection, sizeof(XMFLOAT4X4)) == 0,
            "Sub-texel camera movement must retain the snapped shadow projection.");
    bool rejected = false;
    try {
        static_cast<void>(renderer::plan_directional_cascades(camera, 1.5F, bounds, {}));
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "A zero light direction must fail before producing nonfinite GPU matrices.");
    camera.far_distance_m = camera.near_distance_m;
    rejected = false;
    try {
        static_cast<void>(renderer::plan_directional_cascades(camera, 1.5F, bounds, {0, 1, 0}));
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "An empty camera clip interval must be rejected.");
}
}

int main() {
    try {
        for (float scale : {0.001F, 1.0F, 1000.0F}) {
            for (float aspect : {0.5F, 1.0F, 2.4F}) {
                coverage(scale, aspect);
            }
        }
        stability_and_rejection();
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
