#pragma once

#include "editor/editor_commands.h"
#include "engine/renderer/frame/viewport_overlay.h"
#include "engine/scene/document.h"

#include <optional>
#include <vector>

namespace tajs::editor
    {
    struct TransformGizmo
        {
        struct Axis
            {
            DirectX::XMFLOAT3                                  direction;
            std::optional <DirectX::XMFLOAT2>                  tip;
            std::array <std::optional <DirectX::XMFLOAT2>, 48> ring;
            };

        DirectX::XMFLOAT3    origin;
        DirectX::XMFLOAT2    center;
        float                span_m;
        std::array <Axis, 3> axes;
        };

    struct AxisDrag
        {
        unsigned          axis;
        DirectX::XMFLOAT3 direction;
        DirectX::XMFLOAT3 normal;
        float             start_distance;
        };

    struct RotationDrag
        {
        unsigned                          axis;
        DirectX::XMFLOAT3                 normal;
        std::optional <DirectX::XMFLOAT3> start_direction;
        DirectX::XMFLOAT2                 start_pixel;
        DirectX::XMFLOAT2                 screen_tangent;
        };

    std::optional <TransformGizmo> make_transform_gizmo(
            scene::Camera const & camera,
            DirectX::FXMMATRIX    world,
            DirectX::XMFLOAT2     viewport,
            TransformTool         tool,
            bool                  use_local_axes
            );
    std::optional <AxisDrag> begin_axis_drag(
            TransformGizmo const & gizmo,
            scene::Camera const &  camera,
            DirectX::XMFLOAT2      pixel,
            DirectX::XMFLOAT2      viewport
            );
    std::optional <float> axis_drag_distance(
            AxisDrag const &      constraint,
            DirectX::XMFLOAT3     origin,
            scene::Camera const & camera,
            DirectX::XMFLOAT2     pixel,
            DirectX::XMFLOAT2     viewport
            );
    std::optional <RotationDrag> begin_rotation_drag(
            TransformGizmo const & gizmo,
            scene::Camera const &  camera,
            DirectX::XMFLOAT2      pixel,
            DirectX::XMFLOAT2      viewport
            );
    std::optional <float> rotation_drag_angle(
            RotationDrag const &  constraint,
            DirectX::XMFLOAT3     origin,
            scene::Camera const & camera,
            DirectX::XMFLOAT2     pixel,
            DirectX::XMFLOAT2     viewport
            );
    bool hit_gizmo_center(TransformGizmo const & gizmo, DirectX::XMFLOAT2 pixel);
    void draw_transform_gizmo(
            TransformGizmo const &                    gizmo,
            DirectX::XMFLOAT2                         viewport,
            TransformTool                             tool,
            std::optional <unsigned>                  active_axis,
            std::vector <renderer::OverlayTriangle> & triangles
            );
    void draw_view_orientation(
            scene::Camera const &                     camera,
            DirectX::XMFLOAT2                         viewport,
            std::vector <renderer::OverlayTriangle> & triangles
            );
    } // namespace tajs::editor
