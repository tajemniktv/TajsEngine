#pragma once

#include "editor/transform_gizmo.h"

#include <variant>

namespace tajs::editor {
class LevelTransformGesture {
public:
    struct Preview {
        scene::SceneDocument    document;
        scene::EntityId         entity;
        std::optional<unsigned> axis;
        TransformTool           tool;
        DirectX::XMFLOAT3       delta;
        DirectX::XMFLOAT3       world{};
        float                   factor;
    };

    LevelTransformGesture() = default;

    static LevelTransformGesture begin(scene::SceneDocument const& document, scene::EntityId entity, DirectX::XMFLOAT4X4 const& world,
                                       TransformGizmo const& gizmo, scene::Camera const& camera, DirectX::XMFLOAT2 pixel,
                                       DirectX::XMFLOAT2 viewport, TransformTool tool);
    static LevelTransformGesture begin_plane(scene::SceneDocument const& document, scene::EntityId entity, DirectX::XMFLOAT4X4 const& world,
                                             TransformGizmo const& gizmo, scene::Camera const& camera, DirectX::XMFLOAT2 pixel,
                                             DirectX::XMFLOAT2 viewport);

    explicit operator bool() const { return move_.has_value(); }
    [[nodiscard]] std::optional<unsigned> active_axis() const;
    [[nodiscard]] DirectX::XMFLOAT4X4 const* initial_world() const;
    [[nodiscard]] scene::SceneDocument const* preview() const;
    [[nodiscard]] bool changed() const;
    [[nodiscard]] std::optional<Preview> update(scene::Camera const& camera, DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport, bool snap,
                                                bool local) const;
    void accept(Preview preview);
    std::optional<scene::SceneDocument> finish(bool cancel);

private:
    struct PlaneDrag {
        DirectX::XMFLOAT3 start;
        DirectX::XMFLOAT3 normal;
        DirectX::XMFLOAT3 x;
        DirectX::XMFLOAT3 z;
    };
    struct UniformScaleDrag {
        float start_y;
    };
    using DragConstraint = std::variant<PlaneDrag, AxisDrag, RotationDrag, UniformScaleDrag>;

    struct Move {
        scene::SceneDocument before;
        scene::EntityId      entity;
        DragConstraint       constraint;
        TransformTool        tool;
        DirectX::XMFLOAT3    object_start;
        DirectX::XMFLOAT4X4  world_start;
        float                span_m;
    };

    LevelTransformGesture(scene::SceneDocument const& document, scene::EntityId entity, DirectX::XMFLOAT4X4 const& world,
                          TransformGizmo const& gizmo, DragConstraint constraint, TransformTool tool);
    [[nodiscard]] std::optional<DirectX::XMFLOAT3> drag_delta(scene::Camera const& camera, DirectX::XMFLOAT2 pixel,
                                                              DirectX::XMFLOAT2 viewport, bool snap_transform) const;

    std::optional<Move>    move_;
    std::optional<Preview> preview_;
};
} // namespace tajs::editor
