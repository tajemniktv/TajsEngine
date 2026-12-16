#include "editor/transform_gizmo.h"

#include "editor/scene_tools.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/terrain.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cmath>

namespace tajs::editor {
namespace {
using namespace DirectX;

constexpr float axis_pixels = 74.0F;
constexpr float minimum_axis_pixels = 20.0F;
constexpr float center_radius = 9.0F;
constexpr float hit_radius = 8.0F;
constexpr float label_offset = 11.0F;

constexpr auto       outline = 0xff342623U;
constexpr auto       center_color = 0xfff5d0c6U;
constexpr auto       highlight = 0xff8ce5e5U;
constexpr std::array axis_colors{0xff8482e7U, 0xff89d1a6U, 0xffeeaa8cU};

XMFLOAT2 offset(XMFLOAT2 point, XMFLOAT2 direction, float const length) {
    return {point.x + direction.x * length, point.y + direction.y * length};
}

XMFLOAT2 difference(XMFLOAT2 a, XMFLOAT2 b) { return {a.x - b.x, a.y - b.y}; }

std::optional<XMFLOAT2> project(FXMVECTOR world, FXMMATRIX view_projection, XMFLOAT2 viewport) {
    XMFLOAT4 clip{};
    XMStoreFloat4(&clip, XMVector4Transform(XMVectorSetW(world, 1.0F), view_projection));
    if (!(clip.w > 0.0F && clip.z >= 0.0F && clip.z <= clip.w)) {
        return std::nullopt;
    }
    XMFLOAT2 const pixel{(clip.x / clip.w + 1.0F) * viewport.x * 0.5F - 0.5F, (1.0F - clip.y / clip.w) * viewport.y * 0.5F - 0.5F};
    return std::isfinite(pixel.x) && std::isfinite(pixel.y) ? std::optional{pixel} : std::nullopt;
}

class GizmoDrawing {
public:
    GizmoDrawing(XMFLOAT2 viewport, std::vector<renderer::OverlayTriangle>& triangles) : viewport_(viewport), triangles_(triangles) {}

    void triangle(XMFLOAT2 a, XMFLOAT2 b, XMFLOAT2 c, std::uint32_t const color) {
        auto const clip = [&](XMFLOAT2 p) {
            return XMFLOAT2{2.0F * (p.x + 0.5F) / viewport_.x - 1.0F, 1.0F - 2.0F * (p.y + 0.5F) / viewport_.y};
        };
        triangles_.push_back({.corners = {clip(a), clip(b), clip(c)}, .rgba = color});
    }

    void stroke(XMFLOAT2 from, XMFLOAT2 to, float const radius, std::uint32_t const color) {
        auto const  line = difference(to, from);
        float const length = std::hypot(line.x, line.y);
        if (length < 0.001F) {
            return;
        }
        XMFLOAT2 const normal{-line.y / length, line.x / length};
        auto const     a = offset(from, normal, radius);
        auto const     b = offset(from, normal, -radius);
        auto const     c = offset(to, normal, radius);
        auto const     d = offset(to, normal, -radius);
        triangle(a, b, c, color);
        triangle(c, b, d, color);
    }

    void diamond(XMFLOAT2 center, float const radius, std::uint32_t const color) {
        XMFLOAT2 const top{center.x, center.y - radius}, bottom{center.x, center.y + radius};
        triangle(top, {center.x - radius, center.y}, bottom, color);
        triangle(top, bottom, {center.x + radius, center.y}, color);
    }

    void axis_label(unsigned const axis, XMFLOAT2 center, float const radius, std::uint32_t const color) {
        float const x = center.x, y = center.y;
        switch (axis) {
            case 0U:
                stroke({x - 3.0F, y - 4.0F}, {x + 3.0F, y + 4.0F}, radius, color);
                stroke({x + 3.0F, y - 4.0F}, {x - 3.0F, y + 4.0F}, radius, color);
                break;
            case 1U:
                stroke({x - 3.0F, y - 4.0F}, {x, y}, radius, color);
                stroke({x + 3.0F, y - 4.0F}, {x, y}, radius, color);
                stroke({x, y}, {x, y + 4.0F}, radius, color);
                break;
            case 2U:
                stroke({x - 3.0F, y - 4.0F}, {x + 3.0F, y - 4.0F}, radius, color);
                stroke({x + 3.0F, y - 4.0F}, {x - 3.0F, y + 4.0F}, radius, color);
                stroke({x - 3.0F, y + 4.0F}, {x + 3.0F, y + 4.0F}, radius, color);
                break;
            default:
                break;
        }
    }

private:
    XMFLOAT2                                viewport_;
    std::vector<renderer::OverlayTriangle>& triangles_;
};

float distance_to_axis(XMFLOAT3 origin, XMFLOAT3 point, XMFLOAT3 axis) {
    return XMVectorGetX(XMVector3Dot(XMLoadFloat3(&point) - XMLoadFloat3(&origin), XMLoadFloat3(&axis)));
}

std::optional<XMFLOAT3> direction_in_plane(scene::Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport, XMFLOAT3 origin,
                                           XMFLOAT3 normal) {
    auto const hit = viewport_plane_point(camera, pixel, viewport, origin, normal);
    if (!hit) {
        return std::nullopt;
    }
    auto const delta = XMLoadFloat3(&*hit) - XMLoadFloat3(&origin);
    if (XMVectorGetX(XMVector3LengthSq(delta)) <= 1e-10F) {
        return std::nullopt;
    }
    XMFLOAT3 direction{};
    XMStoreFloat3(&direction, XMVector3Normalize(delta));
    return direction;
}
} // namespace

std::optional<TransformGizmo> make_transform_gizmo(scene::Camera const& camera, FXMMATRIX world, XMFLOAT2 viewport, TransformTool tool,
                                                   bool const use_local_axes) {
    if (viewport.x <= 0.0F || viewport.y <= 0.0F) {
        return std::nullopt;
    }
    auto const view = camera.view();
    auto const projection = camera.projection(viewport.x / viewport.y);
    auto const view_projection = view * projection;
    auto const center = project(world.r[3], view_projection, viewport);
    if (!center) {
        return std::nullopt;
    }
    auto const     depth = XMVectorGetZ(XMVector4Transform(world.r[3], view));
    float const    size = (2.0F * depth / (viewport.y * std::abs(XMVectorGetY(projection.r[1])))) * axis_pixels;
    TransformGizmo result{};
    XMStoreFloat3(&result.origin, world.r[3]);
    result.center = *center;
    result.span_m = size;
    auto const axes = use_local_axes ? scene::transform_orientation(world) : XMMatrixIdentity();
    for (unsigned axis = 0U; axis < result.axes.size(); ++axis) {
        auto const direction = axes.r[axis];
        auto&      handle = result.axes[axis];
        XMStoreFloat3(&handle.direction, direction);
        if (tool == TransformTool::Rotate || tool == TransformTool::Combined) {
            auto const u = axes.r[(axis + 1U) % 3U] * size;
            auto const v = axes.r[(axis + 2U) % 3U] * size;
            for (unsigned i = 0U; i < handle.ring.size(); ++i) {
                float const angle = XM_2PI * static_cast<float>(i) / static_cast<float>(handle.ring.size());
                handle.ring[i] = project(world.r[3] + u * std::cos(angle) + v * std::sin(angle), view_projection, viewport);
            }
        }
        if (auto const tip =
                tool != TransformTool::Rotate ? project(world.r[3] + direction * size, view_projection, viewport) : std::nullopt) {
            auto const delta = difference(*tip, *center);
            auto const length = std::hypot(delta.x, delta.y);
            if (length >= minimum_axis_pixels) {
                // Keep the arrows readable near the camera's field-of-view edges.
                handle.tip = offset(*center, delta, std::min(1.0F, 1.25F * axis_pixels / length));
            }
        }
    }
    return result;
}

bool hit_gizmo_center(TransformGizmo const& gizmo, XMFLOAT2 pixel) {
    auto const delta = difference(pixel, gizmo.center);
    return std::hypot(delta.x, delta.y) <= center_radius;
}

bool hit_scale_handle(TransformGizmo const& gizmo, XMFLOAT2 pixel) {
    for (auto const& axis : gizmo.axes) {
        if (axis.tip && std::hypot(axis.tip->x - pixel.x, axis.tip->y - pixel.y) <= 8.0F) {
            return true;
        }
    }
    return false;
}

std::optional<AxisDrag> begin_axis_drag(TransformGizmo const& gizmo, scene::Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport) {
    if (hit_gizmo_center(gizmo, pixel)) {
        return std::nullopt;
    }
    std::optional<unsigned> picked;
    float                   nearest = hit_radius;
    auto const              delta = difference(pixel, gizmo.center);
    for (unsigned axis = 0U; axis < gizmo.axes.size(); ++axis) {
        if (auto const tip = gizmo.axes[axis].tip) {
            auto const  line = difference(*tip, gizmo.center);
            float const length = std::hypot(line.x, line.y);
            float const fraction =
                std::clamp((line.x * delta.x + line.y * delta.y) / (length * length), 0.0F, 1.0F + label_offset / length);
            float const distance = std::hypot(delta.x - line.x * fraction, delta.y - line.y * fraction);
            if (distance <= nearest) {
                picked = axis;
                nearest = distance;
            }
        }
    }
    if (!picked) {
        return std::nullopt;
    }
    auto const direction = gizmo.axes[*picked].direction;
    auto const axis = XMLoadFloat3(&direction);
    auto const from_origin = XMLoadFloat3(&camera.position) - XMLoadFloat3(&gizmo.origin);
    // This plane contains the chosen axis and faces the camera as directly as that axis permits.
    XMFLOAT3 normal{};
    XMStoreFloat3(&normal, XMVector3Normalize(from_origin - axis * XMVector3Dot(from_origin, axis)));
    if (auto const start = viewport_plane_point(camera, pixel, viewport, gizmo.origin, normal)) {
        return AxisDrag{
            .axis = *picked, .direction = direction, .normal = normal, .start_distance = distance_to_axis(gizmo.origin, *start, direction)};
    }
    return std::nullopt;
}

std::optional<float> axis_drag_distance(AxisDrag const& constraint, XMFLOAT3 origin, scene::Camera const& camera, XMFLOAT2 pixel,
                                        XMFLOAT2 viewport) {
    auto const hit = viewport_plane_point(camera, pixel, viewport, origin, constraint.normal);
    if (!hit) {
        return std::nullopt;
    }
    return distance_to_axis(origin, *hit, constraint.direction) - constraint.start_distance;
}

std::optional<RotationDrag> begin_rotation_drag(TransformGizmo const& gizmo, scene::Camera const& camera, XMFLOAT2 pixel,
                                                XMFLOAT2 viewport) {
    if (hit_gizmo_center(gizmo, pixel)) {
        return std::nullopt;
    }
    std::optional<RotationDrag> closest;
    float                       nearest = hit_radius;
    for (unsigned axis = 0U; axis < gizmo.axes.size(); ++axis) {
        auto const& handle = gizmo.axes[axis];
        for (std::size_t i = 0ULL; i < handle.ring.size(); ++i) {
            auto const a = handle.ring[i];
            auto const b = handle.ring[(i + 1ULL) % handle.ring.size()];
            if (!a || !b) {
                continue;
            }
            auto const edge = difference(*b, *a);
            auto const len = std::hypot(edge.x, edge.y);
            if (len < 0.25F) {
                continue;
            }
            XMFLOAT2 const tangent{edge.x / len, edge.y / len};
            auto const     delta = difference(pixel, *a);
            auto const     along = std::clamp(delta.x * tangent.x + delta.y * tangent.y, 0.F, len);
            auto const     off = difference(pixel, offset(*a, tangent, along));
            auto const     distance = std::hypot(off.x, off.y);
            if (distance > nearest) {
                continue;
            }
            nearest = distance;
            closest = RotationDrag{
                .axis = axis, .normal = handle.direction, .start_direction = std::nullopt, .start_pixel = pixel, .screen_tangent = tangent};
        }
    }
    if (closest) {
        auto const from_camera = XMVector3Normalize(XMLoadFloat3(&gizmo.origin) - XMLoadFloat3(&camera.position));
        // An edge-on ring uses the screen tangent because its plane is poorly conditioned.
        if (auto const face = XMVectorGetX(XMVector3Dot(from_camera, XMLoadFloat3(&closest->normal))); std::abs(face) > 0.18F) {
            closest->start_direction = direction_in_plane(camera, pixel, viewport, gizmo.origin, closest->normal);
        }
    }
    return closest;
}

std::optional<float> rotation_drag_angle(RotationDrag const& constraint, XMFLOAT3 origin, scene::Camera const& camera, XMFLOAT2 pixel,
                                         XMFLOAT2 viewport) {
    if (!constraint.start_direction) {
        auto const delta = difference(pixel, constraint.start_pixel);
        auto const distance = delta.x * constraint.screen_tangent.x + delta.y * constraint.screen_tangent.y;
        return XMConvertToDegrees(distance / axis_pixels);
    }
    auto const hit = direction_in_plane(camera, pixel, viewport, origin, constraint.normal);
    if (!hit) {
        return std::nullopt;
    }
    auto const  start = XMLoadFloat3(&*constraint.start_direction);
    auto const  end = XMLoadFloat3(&*hit);
    auto const  cross = XMVector3Cross(start, end);
    float const sin_angle = XMVectorGetX(XMVector3Dot(cross, XMLoadFloat3(&constraint.normal)));
    float const cos_angle = XMVectorGetX(XMVector3Dot(start, end));
    return XMConvertToDegrees(std::atan2(sin_angle, cos_angle));
}

void draw_transform_gizmo(TransformGizmo const& gizmo, XMFLOAT2 viewport, TransformTool tool, std::optional<unsigned> active_axis,
                          std::vector<renderer::OverlayTriangle>& triangles) {
    GizmoDrawing shape(viewport, triangles);
    for (unsigned axis = 0U; axis < gizmo.axes.size(); ++axis) {
        if (active_axis && *active_axis != axis) {
            continue;
        }
        auto const color = active_axis ? highlight : axis_colors[axis];
        if (tool == TransformTool::Rotate || tool == TransformTool::Combined) {
            auto const& ring = gizmo.axes[axis].ring;
            for (std::size_t i = 0ULL; i < ring.size(); ++i) {
                if (auto const next = ring[(i + 1ULL) % ring.size()]; ring[i] && next) {
                    shape.stroke(*ring[i], *next, 2.7F, outline);
                    shape.stroke(*ring[i], *next, 1.3F, color);
                }
            }
            if (tool == TransformTool::Rotate) {
                continue;
            }
        }
        if (!gizmo.axes[axis].tip) {
            continue;
        }
        auto const     tip = *gizmo.axes[axis].tip;
        auto const     line = difference(tip, gizmo.center);
        auto const     length = std::hypot(line.x, line.y);
        XMFLOAT2 const along{line.x / length, line.y / length};
        XMFLOAT2 const normal{-along.y, along.x};
        auto const     stem_end = offset(tip, along, -8.0F);
        auto const     arrow_base = offset(tip, along, -11.0F);
        auto const     label = offset(tip, along, label_offset);
        shape.stroke(gizmo.center, stem_end, 3.0F, outline);
        shape.stroke(gizmo.center, stem_end, 1.5F, color);
        if (tool == TransformTool::Scale || tool == TransformTool::Combined) {
            shape.diamond(tip, 7.0F, outline);
            shape.diamond(tip, 5.0F, color);
        } else {
            shape.triangle(offset(tip, along, 2.0F), offset(arrow_base, normal, -6.0F), offset(arrow_base, normal, 6.0F), outline);
            shape.triangle(tip, offset(arrow_base, normal, -4.0F), offset(arrow_base, normal, 4.0F), color);
        }
        shape.axis_label(axis, label, 2.0F, outline);
        shape.axis_label(axis, label, 0.85F, color);
    }
    if (tool != TransformTool::Rotate) {
        shape.diamond(gizmo.center, 6.0F, outline);
        shape.diamond(gizmo.center, 4.0F, center_color);
    }
}

void draw_view_orientation(scene::Camera const& camera, XMFLOAT2 viewport, std::vector<renderer::OverlayTriangle>& triangles) {
    if (viewport.x < 95.0F || viewport.y < 95.0F) {
        return;
    }
    constexpr std::array    colors{0xffa197efU, 0xffacdcb1U, 0xffe9bbabU};
    constexpr float         extent = 26.0F;
    XMFLOAT2 const          center{41.0F, viewport.y - 41.0F};
    auto const              orientation = camera.view();
    GizmoDrawing            shape(viewport, triangles);
    std::optional<unsigned> depth_axis;
    for (unsigned axis = 0U; axis < colors.size(); ++axis) {
        auto const     direction = orientation.r[axis];
        XMFLOAT2 const projected{XMVectorGetX(direction), -XMVectorGetY(direction)};
        float const    length = std::hypot(projected.x, projected.y);
        if (length < 0.21F) {
            depth_axis = axis;
            continue;
        }
        auto const tip = offset(center, projected, extent);
        auto const caption = offset(tip, projected, 9.0F / length);
        shape.stroke(center, tip, 2.0F, outline);
        shape.stroke(center, tip, 0.9F, colors[axis]);
        shape.diamond(tip, 2.8F, colors[axis]);
        shape.axis_label(axis, caption, 1.8F, outline);
        shape.axis_label(axis, caption, 0.8F, colors[axis]);
    }
    shape.diamond(center, 3.0F, outline);
    shape.diamond(center, 1.7F, depth_axis ? colors[*depth_axis] : 0xffd3c8b8U);
    if (depth_axis) {
        XMFLOAT2 const caption{center.x - 10.0F, center.y + 10.0F};
        shape.axis_label(*depth_axis, caption, 1.8F, outline);
        shape.axis_label(*depth_axis, caption, 0.8F, colors[*depth_axis]);
    }
}

void draw_terrain_brush(assets::TerrainSource const& source, XMFLOAT4X4 const& transform, XMFLOAT2 center, float radius, bool stroking,
                        bool cutout_tool, scene::Camera const& camera, XMFLOAT2 viewport,
                        std::vector<renderer::OverlayTriangle>& triangles) {
    if (viewport.x <= 0.F || viewport.y <= 0.F) {
        return;
    }
    auto const local_to_clip = XMLoadFloat4x4(&transform) * camera.view() * camera.projection(viewport.x / viewport.y);
    auto const project_point = [&](float x, float z) -> std::optional<XMFLOAT2> {
        auto const height = assets::terrain_surface_height(source, x, z, cutout_tool);
        return height ? project(XMVectorSet(x, *height, z, 1.F), local_to_clip, viewport) : std::nullopt;
    };
    auto const   color = stroking ? highlight : center_color;
    GizmoDrawing drawing(viewport, triangles);
    if (auto const pixel = project_point(center.x, center.y)) {
        drawing.diamond(*pixel, 4.F, outline);
        drawing.diamond(*pixel, 2.F, color);
    }
    constexpr int segments = 48;
    auto          previous = project_point(center.x + radius, center.y);
    for (int segment = 1; segment <= segments; ++segment) {
        float const angle = XM_2PI * static_cast<float>(segment) / segments;
        auto const  point = project_point(center.x + radius * std::cos(angle), center.y + radius * std::sin(angle));
        if (previous && point) {
            drawing.stroke(*previous, *point, 2.F, outline);
            drawing.stroke(*previous, *point, 1.F, color);
        }
        previous = point;
    }
}

void draw_placement_outline(scene::RenderWorldSnapshot const& world, XMFLOAT3 position, scene::Camera const& view, XMFLOAT2 viewport,
                            std::vector<renderer::OverlayTriangle>& triangles) {
    if (viewport.x <= 0.F || viewport.y <= 0.F) {
        return;
    }
    auto const   projection = view.view() * view.projection(viewport.x / viewport.y);
    auto const   translation = XMLoadFloat3(&position);
    GizmoDrawing outline(viewport, triangles);
    if (auto const anchor = project(translation, projection, viewport)) {
        outline.diamond(*anchor, 4.F, 0xffe69ecaU);
    }
    auto const line = [&](FXMVECTOR a, FXMVECTOR b) {
        auto const first = project(a + translation, projection, viewport);
        auto const last = project(b + translation, projection, viewport);
        if (first && last) {
            outline.stroke(*first, *last, .8F, 0xbbe69ecaU);
        }
    };
    auto const fill = [&](FXMVECTOR a, FXMVECTOR b, FXMVECTOR c) {
        auto const first = project(a + translation, projection, viewport);
        auto const second = project(b + translation, projection, viewport);
        auto const third = project(c + translation, projection, viewport);
        if (first && second && third) {
            outline.triangle(*first, *second, *third, 0x32e69ecaU);
        }
    };
    auto const box = [&](scene::Bounds const& bounds, FXMMATRIX transform) {
        auto const corner = [&](unsigned i) {
            return XMVector3TransformCoord(XMVectorSet(i & 1 ? bounds.max.x : bounds.min.x, i & 2 ? bounds.max.y : bounds.min.y,
                                                       i & 4 ? bounds.max.z : bounds.min.z, 1.F),
                                           transform);
        };
        for (auto const axis : {1U, 2U, 4U}) {
            auto const b = axis == 4U ? 1U : axis * 2U;
            auto const c = 7U ^ axis ^ b;
            for (auto const a : {0U, axis}) {
                fill(corner(a), corner(a | b), corner(a | b | c));
                fill(corner(a), corner(a | b | c), corner(a | c));
            }
        }
        for (unsigned i = 0; i < 8; ++i) {
            for (auto const axis : {1U, 2U, 4U}) {
                if (!(i & axis)) {
                    line(corner(i), corner(i | axis));
                }
            }
        }
    };
    std::size_t indices = 0;
    for (auto const& section : world.sections) {
        indices += section.mesh->indices.size();
        if (indices > 720) {
            if (world.sections.size() > 64) {
                box(world.bounds, XMMatrixIdentity());
            } else {
                for (auto const& part : world.sections) {
                    box({part.mesh->min, part.mesh->max}, XMLoadFloat4x4(&part.transform));
                }
            }
            return;
        }
    }
    if (world.sections.empty()) {
        box(world.bounds, XMMatrixIdentity());
        return;
    }
    for (auto const& section : world.sections) {
        auto const& mesh = *section.mesh;
        auto const  transform = XMLoadFloat4x4(&section.transform);
        auto const  point = [&](std::size_t index) {
            return XMVector3TransformCoord(XMLoadFloat3(&mesh.vertices[mesh.indices[index]].position), transform);
        };
        auto const stride = assets::vertices_per_primitive(mesh.topology);
        if (stride < 2) {
            box(section.bounds, XMMatrixIdentity());
            continue;
        }
        for (std::size_t base = 0; base < mesh.indices.size(); base += stride) {
            line(point(base), point(base + 1));
            if (stride == 3) {
                fill(point(base), point(base + 1), point(base + 2));
                line(point(base + 1), point(base + 2));
                line(point(base + 2), point(base));
            }
        }
    }
}

void draw_collision(assets::SharedCollisionGeometry const& collision, scene::Camera const& camera, XMFLOAT2 viewport,
                    std::vector<renderer::OverlayTriangle>& triangles) {
    if (viewport.x <= 0.F || viewport.y <= 0.F) {
        return;
    }
    auto const   projection = camera.view() * camera.projection(viewport.x / viewport.y);
    GizmoDrawing drawing(viewport, triangles);
    // Bound the overlay independently of source triangle count. Spread samples
    // over the entire shape, including later parts of a compound collider.
    std::size_t total = 0;
    for (auto const& part : collision.triangles) {
        if (part.mesh) {
            total += part.mesh->indices.size() / 3;
        }
    }
    auto const  count = std::min(total, collision_preview_triangle_limit);
    std::size_t first = 0, sample = 0;
    for (auto const& part : collision.triangles) {
        if (!part.mesh) {
            continue;
        }
        auto const& mesh = *part.mesh;
        auto const  end = first + mesh.indices.size() / 3;
        while (sample < count) {
            auto const face = sample * total / count;
            if (face >= end) {
                break;
            }
            ++sample;
            std::array<std::optional<XMFLOAT2>, 3> corners;
            for (unsigned i = 0; i < 3; ++i) {
                auto const vertex = mesh.indices[(face - first) * 3 + i];
                if (vertex < mesh.vertices.size()) {
                    corners[i] = project(XMLoadFloat3(&mesh.vertices[vertex].position), projection, viewport);
                }
            }
            for (unsigned i = 0; i < 3; ++i) {
                auto const& next = corners[(i + 1) % 3];
                if (corners[i] && next) {
                    drawing.stroke(*corners[i], *next, 1.F, 0xcb80f065U);
                }
            }
        }
        first = end;
    }
}

void draw_navigation(scene::NavigationSettings const& settings, std::span<XMFLOAT3 const> samples,
                     std::span<std::array<DirectX::XMFLOAT3, 2> const> edges, scene::Camera const& camera, XMFLOAT2 viewport,
                     std::vector<renderer::OverlayTriangle>& triangles) {
    if (viewport.x <= 0.F || viewport.y <= 0.F) {
        return;
    }
    auto const   projection = camera.view() * camera.projection(viewport.x / viewport.y);
    GizmoDrawing drawing(viewport, triangles);
    auto const   volume = [&](scene::Bounds const& bounds, std::uint32_t color) {
        std::array<std::optional<XMFLOAT2>, 8> corners;
        for (unsigned i = 0; i < corners.size(); ++i) {
            corners[i] = project(XMVectorSet(i & 1 ? bounds.max.x : bounds.min.x, i & 2 ? bounds.max.y : bounds.min.y,
                                             i & 4 ? bounds.max.z : bounds.min.z, 1.F),
                                 projection, viewport);
        }
        for (unsigned i = 0; i < corners.size(); ++i) {
            for (auto const axis : {1U, 2U, 4U}) {
                if (!(i & axis) && corners[i] && corners[i | axis]) {
                    drawing.stroke(*corners[i], *corners[i | axis], 1.F, color);
                }
            }
        }
    };
    volume(settings.bounds, 0xff81c7ffU);
    for (auto const& exclusion : settings.exclusions) {
        volume(exclusion, 0xffffac73U);
    }
    for (auto const& [from, to] : edges) {
        auto a = project(XMLoadFloat3(&from), projection, viewport);
        auto b = project(XMLoadFloat3(&to), projection, viewport);
        if (a && b)
            drawing.stroke(*a, *b, 1.F, 0xdf8deaaeU);
    }
    for (auto const& sample : samples) {
        if (auto const pixel = project(XMLoadFloat3(&sample), projection, viewport)) {
            drawing.diamond(*pixel, 1.8F, 0xbb8deaaeU);
        }
    }
}

void draw_component_guides(scene::SceneDocument const& document, scene::EntityId entity, scene::Camera const& view, XMFLOAT2 viewport,
                           std::vector<renderer::OverlayTriangle>& triangles) {
    if (!entity || viewport.x <= 0.0F || viewport.y <= 0.0F) {
        return;
    }
    auto const  index = document.index(entity);
    auto const* camera_component = document.try_get<scene::CameraComponent>(entity);
    auto const* light_component = document.try_get<scene::LightComponent>(entity);
    if (!index || (!camera_component && !light_component)) {
        return;
    }
    float const  aspect = viewport.x / viewport.y;
    auto const   view_projection = view.view() * view.projection(aspect);
    GizmoDrawing shape(viewport, triangles);
    auto const   line = [&](FXMVECTOR a, FXMVECTOR b, std::uint32_t color) {
        auto const first = project(a, view_projection, viewport);
        auto const last = project(b, view_projection, viewport);
        if (first && last) {
            shape.stroke(*first, *last, 1.1F, color);
        }
    };
    auto const transforms = scene::EntityTransforms(document);
    auto const world = transforms.world(*index);
    auto const position = world.r[3];
    if (camera_component) {
        auto const  camera = scene::evaluate_entity_camera(document, entity);
        auto const  forward = camera.forward();
        auto const  inverse_view = XMMatrixInverse(nullptr, camera.view());
        auto const  right = inverse_view.r[0];
        auto const  up = inverse_view.r[1];
        bool const  orthographic = camera.projection_kind == scene::CameraProjection::Orthographic;
        float const distance = camera.far_distance_m == 0.0F ? 3.5F : std::min(3.5F, camera.far_distance_m);
        float const half_height =
            orthographic ? camera.orthographic_height_m * 0.5F : distance * std::tan(XMConvertToRadians(camera.vertical_fov_degrees * .5F));
        auto const       horizontal = right * (orthographic ? camera.orthographic_width_m * 0.5F
                                                            : (camera.aspect_ratio > 0.0F ? camera.aspect_ratio : aspect) * half_height);
        auto const       vertical = up * half_height;
        auto const       tip = position + distance * forward;
        std::array const corners{tip - horizontal - vertical, tip - horizontal + vertical, tip + horizontal + vertical,
                                 tip + horizontal - vertical};
        for (unsigned i = 0U; i < corners.size(); ++i) {
            line(orthographic ? corners[i] - distance * forward : position, corners[i], 0xffeeaa8cU);
            line(corners[i], corners[(i + 1U) % corners.size()], 0xffeeaa8cU);
        }
    }
    if (auto const* light = light_component) {
        constexpr std::uint32_t color = 0xff8ce5e5U;
        float const             extent = light->kind == scene::LightKind::Directional ? 1.7F
                                         : light->properties.range == 0.0F            ? 2.5F
                                                                                      : std::min(2.5F, light->properties.range);
        if (light->kind == scene::LightKind::Point) {
            for (unsigned axis = 0U; axis < 3U; ++axis) {
                auto const ray = XMVector3Normalize(world.r[axis]) * extent;
                line(position - ray, position + ray, color);
            }
        } else {
            auto const forward = XMVector3Normalize(world.r[2]);
            auto const end = position + forward * extent;
            line(position, end, color);
            if (light->kind == scene::LightKind::Area) {
                auto const horizontal = world.r[0] * (light->properties.width_m * .5F);
                auto const vertical = world.r[1] * (light->properties.height_m * .5F);
                if (light->properties.ellipse) {
                    auto previous = position + horizontal;
                    for (unsigned i = 1; i <= 48; ++i) {
                        auto const angle = XM_2PI * float(i) / 48.F;
                        auto const point = position + horizontal * std::cos(angle) + vertical * std::sin(angle);
                        line(previous, point, color);
                        previous = point;
                    }
                } else {
                    std::array const corners{position - horizontal - vertical, position - horizontal + vertical,
                                             position + horizontal + vertical, position + horizontal - vertical};
                    for (unsigned i = 0; i < 4; ++i) {
                        line(corners[i], corners[(i + 1) % 4], color);
                    }
                }
                return;
            }
            auto const radius =
                light->kind == scene::LightKind::Spot ? extent * std::tan(XMConvertToRadians(light->properties.outer_degrees)) : .25F;
            for (unsigned axis = 0U; axis < 2U; ++axis) {
                auto const side = XMVector3Normalize(world.r[axis]) * radius;
                line(position, end + side, color);
                line(position, end - side, color);
                line(end - side, end + side, color);
            }
        }
    }
}
} // namespace tajs::editor
