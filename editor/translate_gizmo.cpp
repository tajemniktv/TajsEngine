#include "editor/translate_gizmo.h"

#include "editor/scene_tools.h"

#include <algorithm>
#include <cmath>

namespace tajs::editor {
namespace {
using namespace DirectX;

constexpr float axis_pixels = 74;
constexpr float minimum_axis_pixels = 20;
constexpr float center_radius = 9;
constexpr float hit_radius = 8;
constexpr float label_offset = 11;

constexpr auto outline = 0xff342623u;
constexpr auto center_color = 0xfff5d0c6u;
constexpr auto highlight = 0xff8ce5e5u;
constexpr std::array axis_colors{0xff8482e7u, 0xff89d1a6u, 0xffeeaa8cu};

XMFLOAT2 offset(XMFLOAT2 point, XMFLOAT2 direction, float length) {
    return {point.x + direction.x * length, point.y + direction.y * length};
}

XMFLOAT2 difference(XMFLOAT2 a, XMFLOAT2 b) {
    return {a.x - b.x, a.y - b.y};
}

std::optional<XMFLOAT2> project(FXMVECTOR world, FXMMATRIX view_projection, XMFLOAT2 viewport) {
    XMFLOAT4 clip;
    XMStoreFloat4(&clip, XMVector4Transform(XMVectorSetW(world, 1), view_projection));
    if (!(clip.w > 0 && clip.z >= 0 && clip.z <= clip.w)) {
        return std::nullopt;
    }
    const XMFLOAT2 pixel{(clip.x / clip.w + 1) * viewport.x * 0.5f - 0.5f,
                         (1 - clip.y / clip.w) * viewport.y * 0.5f - 0.5f};
    return std::isfinite(pixel.x) && std::isfinite(pixel.y) ? std::optional{pixel} : std::nullopt;
}

class GizmoDrawing {
public:
    GizmoDrawing(XMFLOAT2 viewport, std::vector<renderer::OverlayTriangle> &triangles)
        : viewport_(viewport), triangles_(triangles) {}

    void triangle(XMFLOAT2 a, XMFLOAT2 b, XMFLOAT2 c, std::uint32_t color) {
        const auto clip = [&](XMFLOAT2 p) {
            return XMFLOAT2{2 * (p.x + 0.5f) / viewport_.x - 1, 1 - 2 * (p.y + 0.5f) / viewport_.y};
        };
        triangles_.push_back({{clip(a), clip(b), clip(c)}, color});
    }

    void stroke(XMFLOAT2 from, XMFLOAT2 to, float radius, std::uint32_t color) {
        const auto line = difference(to, from);
        const float length = std::hypot(line.x, line.y);
        const XMFLOAT2 normal{-line.y / length, line.x / length};
        const auto a = offset(from, normal, radius);
        const auto b = offset(from, normal, -radius);
        const auto c = offset(to, normal, radius);
        const auto d = offset(to, normal, -radius);
        triangle(a, b, c, color);
        triangle(c, b, d, color);
    }

    void diamond(XMFLOAT2 center, float radius, std::uint32_t color) {
        const XMFLOAT2 top{center.x, center.y - radius}, bottom{center.x, center.y + radius};
        triangle(top, {center.x - radius, center.y}, bottom, color);
        triangle(top, bottom, {center.x + radius, center.y}, color);
    }

    void axis_label(unsigned axis, XMFLOAT2 center, float radius, std::uint32_t color) {
        const float x = center.x, y = center.y;
        switch (axis) {
            case 0:
                stroke({x - 3, y - 4}, {x + 3, y + 4}, radius, color);
                stroke({x + 3, y - 4}, {x - 3, y + 4}, radius, color);
                break;
            case 1:
                stroke({x - 3, y - 4}, {x, y}, radius, color);
                stroke({x + 3, y - 4}, {x, y}, radius, color);
                stroke({x, y}, {x, y + 4}, radius, color);
                break;
            case 2:
                stroke({x - 3, y - 4}, {x + 3, y - 4}, radius, color);
                stroke({x + 3, y - 4}, {x - 3, y + 4}, radius, color);
                stroke({x - 3, y + 4}, {x + 3, y + 4}, radius, color);
                break;
        }
    }

private:
    XMFLOAT2 viewport_;
    std::vector<renderer::OverlayTriangle> &triangles_;
};

float distance_to_axis(XMFLOAT3 origin, XMFLOAT3 point, XMFLOAT3 axis) {
    return XMVectorGetX(XMVector3Dot(XMLoadFloat3(&point) - XMLoadFloat3(&origin), XMLoadFloat3(&axis)));
}

} // namespace

std::optional<TranslateGizmo> make_translate_gizmo(const scene::Camera &camera, FXMMATRIX world, XMFLOAT2 viewport,
                                                    bool use_local_axes) {
    if (viewport.x <= 0 || viewport.y <= 0) {
        return std::nullopt;
    }
    const auto view = camera.view();
    const auto projection = camera.projection(viewport.x / viewport.y);
    const auto view_projection = view * projection;
    const auto center = project(world.r[3], view_projection, viewport);
    if (!center) {
        return std::nullopt;
    }
    const auto depth = XMVectorGetZ(XMVector4Transform(world.r[3], view));
    const float size = (2 * depth / (viewport.y * XMVectorGetY(projection.r[1]))) * axis_pixels;
    TranslateGizmo result{};
    XMStoreFloat3(&result.origin, world.r[3]);
    result.center = *center;
    const auto axes = use_local_axes ? world : XMMatrixIdentity();
    for (unsigned axis = 0; axis < result.axes.size(); ++axis) {
        const auto direction = XMVector3Normalize(axes.r[axis]);
        auto &handle = result.axes[axis];
        XMStoreFloat3(&handle.direction, direction);
        if (const auto tip = project(world.r[3] + direction * size, view_projection, viewport)) {
            const auto delta = difference(*tip, *center);
            const auto length = std::hypot(delta.x, delta.y);
            if (length >= minimum_axis_pixels) {
                // Keep the arrows readable near the camera's field-of-view edges.
                handle.tip = offset(*center, delta, std::min(1.0f, 1.25f * axis_pixels / length));
            }
        }
    }
    return result;
}

bool hit_gizmo_center(const TranslateGizmo &gizmo, XMFLOAT2 pixel) {
    const auto delta = difference(pixel, gizmo.center);
    return std::hypot(delta.x, delta.y) <= center_radius;
}

std::optional<TranslateConstraint> begin_axis_drag(const TranslateGizmo &gizmo, const scene::Camera &camera,
                                                   XMFLOAT2 pixel, XMFLOAT2 viewport) {
    if (hit_gizmo_center(gizmo, pixel)) {
        return std::nullopt;
    }
    std::optional<unsigned> picked;
    float nearest = hit_radius;
    const auto delta = difference(pixel, gizmo.center);
    for (unsigned axis = 0; axis < gizmo.axes.size(); ++axis) {
        if (const auto tip = gizmo.axes[axis].tip) {
            const auto line = difference(*tip, gizmo.center);
            const float length = std::hypot(line.x, line.y);
            const float fraction = std::clamp((line.x * delta.x + line.y * delta.y) / (length * length),
                                              0.0f, 1 + label_offset / length);
            const float distance = std::hypot(delta.x - line.x * fraction, delta.y - line.y * fraction);
            if (distance <= nearest) {
                picked = axis;
                nearest = distance;
            }
        }
    }
    if (!picked) {
        return std::nullopt;
    }
    const auto direction = gizmo.axes[*picked].direction;
    const auto axis = XMLoadFloat3(&direction);
    const auto from_origin = XMLoadFloat3(&camera.position) - XMLoadFloat3(&gizmo.origin);
    // This plane contains the chosen axis and faces the camera as directly as that axis permits.
    XMFLOAT3 normal;
    XMStoreFloat3(&normal, XMVector3Normalize(from_origin - axis * XMVector3Dot(from_origin, axis)));
    if (const auto start = viewport_plane_point(camera, pixel, viewport, gizmo.origin, normal)) {
        return TranslateConstraint{*picked, direction, normal, distance_to_axis(gizmo.origin, *start, direction)};
    }
    return std::nullopt;
}

std::optional<XMFLOAT3> translate_on_axis(const TranslateConstraint &constraint, XMFLOAT3 origin,
                                        const scene::Camera &camera, XMFLOAT2 pixel, XMFLOAT2 viewport) {
    const auto hit = viewport_plane_point(camera, pixel, viewport, origin, constraint.normal);
    if (!hit) {
        return std::nullopt;
    }
    const auto distance = distance_to_axis(origin, *hit, constraint.direction) - constraint.start_distance;
    XMFLOAT3 result;
    XMStoreFloat3(&result, XMLoadFloat3(&origin) + XMLoadFloat3(&constraint.direction) * distance);
    return result;
}

void draw_translate_gizmo(const TranslateGizmo &gizmo, XMFLOAT2 viewport, std::optional<unsigned> active_axis,
                          std::vector<renderer::OverlayTriangle> &triangles) {
    GizmoDrawing shape(viewport, triangles);
    for (unsigned axis = 0; axis < gizmo.axes.size(); ++axis) {
        if ((active_axis && *active_axis != axis) || !gizmo.axes[axis].tip) {
            continue;
        }
        const auto tip = *gizmo.axes[axis].tip;
        const auto line = difference(tip, gizmo.center);
        const auto length = std::hypot(line.x, line.y);
        const XMFLOAT2 along{line.x / length, line.y / length};
        const XMFLOAT2 normal{-along.y, along.x};
        const auto stem_end = offset(tip, along, -8);
        const auto arrow_base = offset(tip, along, -11);
        const auto color = active_axis ? highlight : axis_colors[axis];
        const auto label = offset(tip, along, label_offset);
        shape.stroke(gizmo.center, stem_end, 3, outline);
        shape.triangle(offset(tip, along, 2), offset(arrow_base, normal, -6), offset(arrow_base, normal, 6), outline);
        shape.stroke(gizmo.center, stem_end, 1.5f, color);
        shape.triangle(tip, offset(arrow_base, normal, -4), offset(arrow_base, normal, 4), color);
        shape.axis_label(axis, label, 2, outline);
        shape.axis_label(axis, label, 0.85f, color);
    }
    shape.diamond(gizmo.center, 6, outline);
    shape.diamond(gizmo.center, 4, center_color);
}

void draw_view_orientation(const scene::Camera &camera, XMFLOAT2 viewport,
                           std::vector<renderer::OverlayTriangle> &triangles) {
    if (viewport.x < 95 || viewport.y < 95) {
        return;
    }
    constexpr std::array colors{0xffa197efu, 0xffacdcb1u, 0xffe9bbabu};
    constexpr float extent = 26;
    const XMFLOAT2 center{41, viewport.y - 41};
    const auto orientation = camera.view();
    GizmoDrawing shape(viewport, triangles);
    std::optional<unsigned> depth_axis;
    for (unsigned axis = 0; axis < colors.size(); ++axis) {
        const auto direction = orientation.r[axis];
        const XMFLOAT2 projected{XMVectorGetX(direction), -XMVectorGetY(direction)};
        const float length = std::hypot(projected.x, projected.y);
        if (length < 0.21f) {
            depth_axis = axis;
            continue;
        }
        const auto tip = offset(center, projected, extent);
        const auto caption = offset(tip, projected, 9 / length);
        shape.stroke(center, tip, 2, outline);
        shape.stroke(center, tip, 0.9f, colors[axis]);
        shape.diamond(tip, 2.8f, colors[axis]);
        shape.axis_label(axis, caption, 1.8f, outline);
        shape.axis_label(axis, caption, 0.8f, colors[axis]);
    }
    shape.diamond(center, 3, outline);
    shape.diamond(center, 1.7f, depth_axis ? colors[*depth_axis] : 0xffd3c8b8u);
    if (depth_axis) {
        const XMFLOAT2 caption{center.x - 10, center.y + 10};
        shape.axis_label(*depth_axis, caption, 1.8f, outline);
        shape.axis_label(*depth_axis, caption, 0.8f, colors[*depth_axis]);
    }
}

} // namespace tajs::editor
