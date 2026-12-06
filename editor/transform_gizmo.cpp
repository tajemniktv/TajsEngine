#include "editor/transform_gizmo.h"

#include "editor/scene_tools.h"

#include <algorithm>
#include <cmath>

namespace tajs::editor
    {
    namespace
        {
        using namespace DirectX;

        constexpr float axis_pixels         = 74;
        constexpr float minimum_axis_pixels = 20;
        constexpr float center_radius       = 9;
        constexpr float hit_radius          = 8;
        constexpr float label_offset        = 11;

        constexpr auto       outline      = 0xff342623u;
        constexpr auto       center_color = 0xfff5d0c6u;
        constexpr auto       highlight    = 0xff8ce5e5u;
        constexpr std::array axis_colors{0xff8482e7u, 0xff89d1a6u, 0xffeeaa8cu};

        XMFLOAT2 offset(XMFLOAT2 point, XMFLOAT2 direction, float length)
            {
            return {point . x + direction . x * length, point . y + direction . y * length};
            }

        XMFLOAT2 difference(XMFLOAT2 a, XMFLOAT2 b)
            {
            return {a . x - b . x, a . y - b . y};
            }

        std::optional <XMFLOAT2> project(FXMVECTOR world, FXMMATRIX view_projection, XMFLOAT2 viewport)
            {
            XMFLOAT4 clip;
            XMStoreFloat4(&clip, XMVector4Transform(XMVectorSetW(world, 1.0F), view_projection));
            if (!(clip . w > 0.0F && clip . z >= 0.0F && clip . z <= clip . w))
                {
                return std::nullopt;
                }
            const XMFLOAT2 pixel{
                    (clip . x / clip . w + 1.0F) * viewport . x * 0.5f - 0.5f,
                    (1.0F - clip . y / clip . w) * viewport . y * 0.5f - 0.5f
                    };
            return std::isfinite(pixel . x) && std::isfinite(pixel . y) ? std::optional{pixel} : std::nullopt;
            }

        class GizmoDrawing
            {
            public:
                GizmoDrawing(XMFLOAT2 viewport, std::vector <renderer::OverlayTriangle> & triangles)
                    : viewport_(viewport),
                      triangles_(triangles) {}

                void triangle(XMFLOAT2 a, XMFLOAT2 b, XMFLOAT2 c, std::uint32_t color)
                    {
                    const auto clip = [&](XMFLOAT2 p)
                        {
                        return XMFLOAT2{2.0F * (p . x + 0.5f) / viewport_ . x - 1.0F, 1.0F - 2.0F * (p . y + 0.5f) / viewport_ . y};
                        };
                    triangles_ . push_back({{clip(a), clip(b), clip(c)}, color});
                    }

                void stroke(XMFLOAT2 from, XMFLOAT2 to, float radius, std::uint32_t color)
                    {
                    const auto  line   = difference(to, from);
                    const float length = std::hypot(line . x, line . y);
                    if (length < 0.001f)
                        return;
                    const XMFLOAT2 normal{-line . y / length, line . x / length};
                    const auto     a = offset(from, normal, radius);
                    const auto     b = offset(from, normal, -radius);
                    const auto     c = offset(to, normal, radius);
                    const auto     d = offset(to, normal, -radius);
                    triangle(a, b, c, color);
                    triangle(c, b, d, color);
                    }

                void diamond(XMFLOAT2 center, float radius, std::uint32_t color)
                    {
                    const XMFLOAT2 top{center . x, center . y - radius}, bottom{center . x, center . y + radius};
                    triangle(top, {center . x - radius, center . y}, bottom, color);
                    triangle(top, bottom, {center . x + radius, center . y}, color);
                    }

                void axis_label(unsigned axis, XMFLOAT2 center, float radius, std::uint32_t color)
                    {
                    const float x = center . x, y = center . y;
                    switch (axis)
                        {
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
                        }
                    }

            private:
                XMFLOAT2                                  viewport_;
                std::vector <renderer::OverlayTriangle> & triangles_;
            };

        float distance_to_axis(XMFLOAT3 origin, XMFLOAT3 point, XMFLOAT3 axis)
            {
            return XMVectorGetX(XMVector3Dot(XMLoadFloat3(&point) - XMLoadFloat3(&origin), XMLoadFloat3(&axis)));
            }

        std::optional <XMFLOAT3> direction_in_plane(
                const scene::Camera & camera,
                XMFLOAT2              pixel,
                XMFLOAT2              viewport,
                XMFLOAT3              origin,
                XMFLOAT3              normal
                )
            {
            const auto hit = viewport_plane_point(camera, pixel, viewport, origin, normal);
            if (!hit)
                return std::nullopt;
            const auto delta = XMLoadFloat3(&*hit) - XMLoadFloat3(&origin);
            if (XMVectorGetX(XMVector3LengthSq(delta)) <= 1e-10f)
                return std::nullopt;
            XMFLOAT3 direction;
            XMStoreFloat3(&direction, XMVector3Normalize(delta));
            return direction;
            }
        } // namespace

    std::optional <TransformGizmo> make_transform_gizmo(
            const scene::Camera & camera,
            FXMMATRIX             world,
            XMFLOAT2              viewport,
            TransformTool         tool,
            bool                  use_local_axes
            )
        {
        if (viewport . x <= 0.0F || viewport . y <= 0.0F)
            {
            return std::nullopt;
            }
        const auto view            = camera . view();
        const auto projection      = camera . projection(viewport . x / viewport . y);
        const auto view_projection = view * projection;
        const auto center          = project(world . r[3], view_projection, viewport);
        if (!center)
            {
            return std::nullopt;
            }
        const auto     depth = XMVectorGetZ(XMVector4Transform(world . r[3], view));
        const float    size  = (2.0F * depth / (viewport . y * XMVectorGetY(projection . r[1]))) * axis_pixels;
        TransformGizmo result{};
        XMStoreFloat3(&result . origin, world . r[3]);
        result . center = *center;
        result . span_m = size;
        const auto axes = use_local_axes ? scene::transform_orientation(world) : XMMatrixIdentity();
        for (unsigned axis = 0U; axis < result . axes . size(); ++axis)
            {
            const auto direction = axes . r[axis];
            auto &     handle    = result . axes[axis];
            XMStoreFloat3(&handle . direction, direction);
            if (tool == TransformTool::Rotate)
                {
                const auto u = axes . r[(axis + 1U) % 3U] * size;
                const auto v = axes . r[(axis + 2U) % 3U] * size;
                for (unsigned i = 0U; i < handle . ring . size(); ++i)
                    {
                    const float angle = XM_2PI * static_cast <float>(i) / static_cast <float>(handle . ring . size());
                    handle . ring[i]  = project(world . r[3] + u * std::cos(angle) + v * std::sin(angle), view_projection, viewport);
                    }
                }
            else if (const auto tip = project(world . r[3] + direction * size, view_projection, viewport))
                {
                const auto delta  = difference(*tip, *center);
                const auto length = std::hypot(delta . x, delta . y);
                if (length >= minimum_axis_pixels)
                    {
                    // Keep the arrows readable near the camera's field-of-view edges.
                    handle . tip = offset(*center, delta, std::min(1.0f, 1.25f * axis_pixels / length));
                    }
                }
            }
        return result;
        }

    bool hit_gizmo_center(const TransformGizmo & gizmo, XMFLOAT2 pixel)
        {
        const auto delta = difference(pixel, gizmo . center);
        return std::hypot(delta . x, delta . y) <= center_radius;
        }

    std::optional <AxisDrag> begin_axis_drag(
            const TransformGizmo & gizmo,
            const scene::Camera &  camera,
            XMFLOAT2               pixel,
            XMFLOAT2               viewport
            )
        {
        if (hit_gizmo_center(gizmo, pixel))
            {
            return std::nullopt;
            }
        std::optional <unsigned> picked;
        float                    nearest = hit_radius;
        const auto               delta   = difference(pixel, gizmo . center);
        for (unsigned axis = 0U; axis < gizmo . axes . size(); ++axis)
            {
            if (const auto tip = gizmo . axes[axis] . tip)
                {
                const auto  line     = difference(*tip, gizmo . center);
                const float length   = std::hypot(line . x, line . y);
                const float fraction = std::clamp(
                                                  (line . x * delta . x + line . y * delta . y) / (length * length),
                                                  0.0f,
                                                  1.0F + label_offset / length
                                                 );
                const float distance = std::hypot(delta . x - line . x * fraction, delta . y - line . y * fraction);
                if (distance <= nearest)
                    {
                    picked  = axis;
                    nearest = distance;
                    }
                }
            }
        if (!picked)
            {
            return std::nullopt;
            }
        const auto direction   = gizmo . axes[*picked] . direction;
        const auto axis        = XMLoadFloat3(&direction);
        const auto from_origin = XMLoadFloat3(&camera . position) - XMLoadFloat3(&gizmo . origin);
        // This plane contains the chosen axis and faces the camera as directly as that axis permits.
        XMFLOAT3   normal;
        XMStoreFloat3(&normal, XMVector3Normalize(from_origin - axis * XMVector3Dot(from_origin, axis)));
        if (const auto start = viewport_plane_point(camera, pixel, viewport, gizmo . origin, normal))
            {
            return AxisDrag{*picked, direction, normal, distance_to_axis(gizmo . origin, *start, direction)};
            }
        return std::nullopt;
        }

    std::optional <float> axis_drag_distance(
            const AxisDrag &      constraint,
            XMFLOAT3              origin,
            const scene::Camera & camera,
            XMFLOAT2              pixel,
            XMFLOAT2              viewport
            )
        {
        const auto hit = viewport_plane_point(camera, pixel, viewport, origin, constraint . normal);
        if (!hit)
            {
            return std::nullopt;
            }
        return distance_to_axis(origin, *hit, constraint . direction) - constraint . start_distance;
        }

    std::optional <RotationDrag> begin_rotation_drag(
            const TransformGizmo & gizmo,
            const scene::Camera &  camera,
            XMFLOAT2               pixel,
            XMFLOAT2               viewport
            )
        {
        if (hit_gizmo_center(gizmo, pixel))
            return std::nullopt;
        std::optional <RotationDrag> closest;
        float                        nearest = hit_radius;
        for (unsigned axis = 0U; axis < gizmo . axes . size(); ++axis)
            {
            const auto & handle = gizmo . axes[axis];
            for (std::size_t i = 0ULL; i < handle . ring . size(); ++i)
                {
                const auto a = handle . ring[i];
                const auto b = handle . ring[(i + 1ULL) % handle . ring . size()];
                if (!a || !b)
                    continue;
                const auto edge = difference(*b, *a);
                const auto len  = std::hypot(edge . x, edge . y);
                if (len < 0.25f)
                    continue;
                const XMFLOAT2 tangent{edge . x / len, edge . y / len};
                const auto     delta    = difference(pixel, *a);
                const auto     along    = std::clamp(delta . x * tangent . x + delta . y * tangent . y, 0.f, len);
                const auto     off      = difference(pixel, offset(*a, tangent, along));
                const auto     distance = std::hypot(off . x, off . y);
                if (distance > nearest)
                    continue;
                nearest = distance;
                closest = RotationDrag{axis, handle . direction, std::nullopt, pixel, tangent};
                }
            }
        if (closest)
            {
            const auto from_camera = XMVector3Normalize(XMLoadFloat3(&gizmo . origin) - XMLoadFloat3(&camera . position));
            const auto face        = XMVectorGetX(XMVector3Dot(from_camera, XMLoadFloat3(&closest -> normal)));
            // An edge-on ring uses the screen tangent because its plane is poorly conditioned.
            if (std::abs(face) > 0.18f)
                {
                closest -> start_direction = direction_in_plane(camera, pixel, viewport, gizmo . origin, closest -> normal);
                }
            }
        return closest;
        }

    std::optional <float> rotation_drag_angle(
            const RotationDrag &  constraint,
            XMFLOAT3              origin,
            const scene::Camera & camera,
            XMFLOAT2              pixel,
            XMFLOAT2              viewport
            )
        {
        if (!constraint . start_direction)
            {
            const auto delta    = difference(pixel, constraint . start_pixel);
            const auto distance = delta . x * constraint . screen_tangent . x + delta . y * constraint . screen_tangent . y;
            return XMConvertToDegrees(distance / axis_pixels);
            }
        const auto hit = direction_in_plane(camera, pixel, viewport, origin, constraint . normal);
        if (!hit)
            return std::nullopt;
        const auto  start     = XMLoadFloat3(&*constraint . start_direction);
        const auto  end       = XMLoadFloat3(&*hit);
        const auto  cross     = XMVector3Cross(start, end);
        const float sin_angle = XMVectorGetX(XMVector3Dot(cross, XMLoadFloat3(&constraint . normal)));
        const float cos_angle = XMVectorGetX(XMVector3Dot(start, end));
        return XMConvertToDegrees(std::atan2(sin_angle, cos_angle));
        }

    void draw_transform_gizmo(
            const TransformGizmo &                    gizmo,
            XMFLOAT2                                  viewport,
            TransformTool                             tool,
            std::optional <unsigned>                  active_axis,
            std::vector <renderer::OverlayTriangle> & triangles
            )
        {
        GizmoDrawing shape(viewport, triangles);
        for (unsigned axis = 0U; axis < gizmo . axes . size(); ++axis)
            {
            if (active_axis && *active_axis != axis)
                continue;
            const auto color = active_axis ? highlight : axis_colors[axis];
            if (tool == TransformTool::Rotate)
                {
                const auto & ring = gizmo . axes[axis] . ring;
                for (std::size_t i = 0ULL; i < ring . size(); ++i)
                    {
                    if (const auto next = ring[(i + 1ULL) % ring . size()]; ring[i] && next)
                        {
                        shape . stroke(*ring[i], *next, 2.7f, outline);
                        shape . stroke(*ring[i], *next, 1.3f, color);
                        }
                    }
                continue;
                }
            if (!gizmo . axes[axis] . tip)
                continue;
            const auto     tip    = *gizmo . axes[axis] . tip;
            const auto     line   = difference(tip, gizmo . center);
            const auto     length = std::hypot(line . x, line . y);
            const XMFLOAT2 along{line . x / length, line . y / length};
            const XMFLOAT2 normal{-along . y, along . x};
            const auto     stem_end   = offset(tip, along, -8);
            const auto     arrow_base = offset(tip, along, -11);
            const auto     label      = offset(tip, along, label_offset);
            shape . stroke(gizmo . center, stem_end, 3.0F, outline);
            shape . stroke(gizmo . center, stem_end, 1.5f, color);
            if (tool == TransformTool::Scale)
                {
                shape . diamond(tip, 7.0F, outline);
                shape . diamond(tip, 5.0F, color);
                }
            else
                {
                shape . triangle(offset(tip, along, 2.0F), offset(arrow_base, normal, -6), offset(arrow_base, normal, 6.0F), outline);
                shape . triangle(tip, offset(arrow_base, normal, -4), offset(arrow_base, normal, 4.0F), color);
                }
            shape . axis_label(axis, label, 2.0F, outline);
            shape . axis_label(axis, label, 0.85f, color);
            }
        if (tool != TransformTool::Rotate)
            {
            shape . diamond(gizmo . center, 6.0F, outline);
            shape . diamond(gizmo . center, 4.0F, center_color);
            }
        }

    void draw_view_orientation(
            const scene::Camera &                     camera,
            XMFLOAT2                                  viewport,
            std::vector <renderer::OverlayTriangle> & triangles
            )
        {
        if (viewport . x < 95.0F || viewport . y < 95.0F)
            {
            return;
            }
        constexpr std::array     colors{0xffa197efu, 0xffacdcb1u, 0xffe9bbabu};
        constexpr float          extent = 26;
        const XMFLOAT2           center{41.0F, viewport . y - 41.0F};
        const auto               orientation = camera . view();
        GizmoDrawing             shape(viewport, triangles);
        std::optional <unsigned> depth_axis;
        for (unsigned axis = 0U; axis < colors . size(); ++axis)
            {
            const auto     direction = orientation . r[axis];
            const XMFLOAT2 projected{XMVectorGetX(direction), -XMVectorGetY(direction)};
            const float    length = std::hypot(projected . x, projected . y);
            if (length < 0.21f)
                {
                depth_axis = axis;
                continue;
                }
            const auto tip     = offset(center, projected, extent);
            const auto caption = offset(tip, projected, 9.0F / length);
            shape . stroke(center, tip, 2.0F, outline);
            shape . stroke(center, tip, 0.9f, colors[axis]);
            shape . diamond(tip, 2.8f, colors[axis]);
            shape . axis_label(axis, caption, 1.8f, outline);
            shape . axis_label(axis, caption, 0.8f, colors[axis]);
            }
        shape . diamond(center, 3.0F, outline);
        shape . diamond(center, 1.7f, depth_axis ? colors[*depth_axis] : 0xffd3c8b8u);
        if (depth_axis)
            {
            const XMFLOAT2 caption{center . x - 10.0F, center . y + 10.0F};
            shape . axis_label(*depth_axis, caption, 1.8f, outline);
            shape . axis_label(*depth_axis, caption, 0.8f, colors[*depth_axis]);
            }
        }
    } // namespace tajs::editor
