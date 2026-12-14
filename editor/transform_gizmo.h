#pragma once

#include "editor/editor_commands.h"
#include "engine/renderer/frame/viewport_overlay.h"
#include "engine/scene/document.h"

#include <array>
#include <optional>
#include <vector>

namespace tajs::scene {
struct RenderWorldSnapshot;
}
namespace tajs::assets {
struct TerrainSource;
struct SharedCollisionGeometry;
}

namespace tajs::editor {
struct TransformGizmo {
    struct Axis {
        DirectX::XMFLOAT3                                direction;
        std::optional<DirectX::XMFLOAT2>                 tip;
        std::array<std::optional<DirectX::XMFLOAT2>, 48> ring;
    };

    DirectX::XMFLOAT3   origin;
    DirectX::XMFLOAT2   center;
    float               span_m;
    std::array<Axis, 3> axes;
};

struct AxisDrag {
    unsigned          axis;
    DirectX::XMFLOAT3 direction;
    DirectX::XMFLOAT3 normal;
    float             start_distance;
};

struct RotationDrag {
    unsigned                         axis;
    DirectX::XMFLOAT3                normal;
    std::optional<DirectX::XMFLOAT3> start_direction;
    DirectX::XMFLOAT2                start_pixel;
    DirectX::XMFLOAT2                screen_tangent;
};

std::optional<TransformGizmo> make_transform_gizmo(scene::Camera const& camera, DirectX::FXMMATRIX world, DirectX::XMFLOAT2 viewport,
                                                   TransformTool tool, bool use_local_axes);
std::optional<AxisDrag> begin_axis_drag(TransformGizmo const& gizmo, scene::Camera const& camera, DirectX::XMFLOAT2 pixel,
                                        DirectX::XMFLOAT2 viewport);
std::optional<float> axis_drag_distance(AxisDrag const& constraint, DirectX::XMFLOAT3 origin, scene::Camera const& camera,
                                        DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport);
std::optional<RotationDrag> begin_rotation_drag(TransformGizmo const& gizmo, scene::Camera const& camera, DirectX::XMFLOAT2 pixel,
                                                DirectX::XMFLOAT2 viewport);
std::optional<float> rotation_drag_angle(RotationDrag const& constraint, DirectX::XMFLOAT3 origin, scene::Camera const& camera,
                                         DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport);
bool hit_gizmo_center(TransformGizmo const& gizmo, DirectX::XMFLOAT2 pixel);
bool hit_scale_handle(TransformGizmo const& gizmo, DirectX::XMFLOAT2 pixel);
void draw_transform_gizmo(TransformGizmo const& gizmo, DirectX::XMFLOAT2 viewport, TransformTool tool, std::optional<unsigned> active_axis,
                          std::vector<renderer::OverlayTriangle>& triangles);
void draw_view_orientation(scene::Camera const& camera, DirectX::XMFLOAT2 viewport, std::vector<renderer::OverlayTriangle>& triangles);
void draw_component_guides(scene::SceneDocument const& document, scene::EntityId entity, scene::Camera const& view,
                           DirectX::XMFLOAT2 viewport, std::vector<renderer::OverlayTriangle>& triangles);
void draw_placement_outline(scene::RenderWorldSnapshot const& world, DirectX::XMFLOAT3 position, scene::Camera const& view,
                            DirectX::XMFLOAT2 viewport, std::vector<renderer::OverlayTriangle>& triangles);
void draw_terrain_brush(assets::TerrainSource const& source, DirectX::XMFLOAT4X4 const& transform, DirectX::XMFLOAT2 center, float radius,
                        bool stroking, bool cutout_tool, scene::Camera const& camera, DirectX::XMFLOAT2 viewport,
                        std::vector<renderer::OverlayTriangle>& triangles);
inline constexpr std::size_t collision_preview_triangle_limit = 1600;
void draw_collision(assets::SharedCollisionGeometry const& collision, scene::Camera const& camera, DirectX::XMFLOAT2 viewport,
                    std::vector<renderer::OverlayTriangle>& triangles);
void draw_navigation(scene::NavigationSettings const& settings, std::span<DirectX::XMFLOAT3 const> samples,
                     std::span<std::array<DirectX::XMFLOAT3, 2> const> edges, scene::Camera const& camera, DirectX::XMFLOAT2 viewport,
                     std::vector<renderer::OverlayTriangle>& triangles);
} // namespace tajs::editor
