#include "editor/level_transform.h"

#include "editor/scene_tools.h"
#include "engine/scene/authoring.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tajs::editor {
namespace {
using namespace DirectX;
using scene::Camera;
using scene::LevelDocument;

bool distinct_drag_delta(XMFLOAT3 a, XMFLOAT3 b) { return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z) > 0.0001F; }
} // namespace

LevelTransformGesture::LevelTransformGesture(LevelDocument const& document, scene::EntityId entity, XMFLOAT4X4 const& world,
                                             TransformGizmo const& gizmo, DragConstraint constraint, TransformTool tool)
    : move_(Move{.before = document,
                 .entity = entity,
                 .constraint = constraint,
                 .tool = tool,
                 .object_start = gizmo.origin,
                 .world_start = world,
                 .span_m = gizmo.span_m}) {}

std::optional<unsigned> LevelTransformGesture::active_axis() const {
    if (move_) {
        if (auto const* axis = std::get_if<AxisDrag>(&move_->constraint)) {
            return axis->axis;
        }
        if (auto const* rotation = std::get_if<RotationDrag>(&move_->constraint)) {
            return rotation->axis;
        }
    }
    return std::nullopt;
}

XMFLOAT4X4 const* LevelTransformGesture::initial_world() const { return move_ ? &move_->world_start : nullptr; }

LevelDocument const* LevelTransformGesture::preview() const { return preview_ ? &preview_->document : nullptr; }

bool LevelTransformGesture::changed() const { return preview_ && distinct_drag_delta(preview_->delta, {}); }

LevelTransformGesture LevelTransformGesture::begin_plane(LevelDocument const& document, scene::EntityId entity, XMFLOAT4X4 const& world,
                                                         TransformGizmo const& gizmo, Camera const& camera, XMFLOAT2 pixel,
                                                         XMFLOAT2 viewport) {
    auto const& normal = gizmo.axes[1ULL].direction;
    if (auto const start = viewport_plane_point(camera, pixel, viewport, gizmo.origin, normal)) {
        return LevelTransformGesture(
            document, entity, world, gizmo,
            PlaneDrag{.start = *start, .normal = normal, .x = gizmo.axes[0ULL].direction, .z = gizmo.axes[2ULL].direction},
            TransformTool::Move);
    }
    return {};
}

LevelTransformGesture LevelTransformGesture::begin(LevelDocument const& document, scene::EntityId entity, XMFLOAT4X4 const& world,
                                                   TransformGizmo const& gizmo, Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport,
                                                   TransformTool tool) {
    auto const start_drag = [&](DragConstraint constraint, TransformTool drag_tool) {
        return LevelTransformGesture(document, entity, world, gizmo, constraint, drag_tool);
    };
    if (tool == TransformTool::Combined) {
        if (hit_gizmo_center(gizmo, pixel)) {
            return begin_plane(document, entity, world, gizmo, camera, pixel, viewport);
        } else if (hit_scale_handle(gizmo, pixel)) {
            if (auto const axis = begin_axis_drag(gizmo, camera, pixel, viewport)) {
                return start_drag(*axis, TransformTool::Scale);
            }
        } else if (auto const rotation = begin_rotation_drag(gizmo, camera, pixel, viewport)) {
            return start_drag(*rotation, TransformTool::Rotate);
        } else if (auto const axis = begin_axis_drag(gizmo, camera, pixel, viewport)) {
            return start_drag(*axis, TransformTool::Move);
        }
        return {};
    }
    if (tool == TransformTool::Rotate) {
        auto const rotation = begin_rotation_drag(gizmo, camera, pixel, viewport);
        if (!rotation) {
            return {};
        }
        return start_drag(*rotation, TransformTool::Rotate);
    } else if (hit_gizmo_center(gizmo, pixel)) {
        if (tool == TransformTool::Scale) {
            return start_drag(UniformScaleDrag{pixel.y}, TransformTool::Scale);
        } else {
            return begin_plane(document, entity, world, gizmo, camera, pixel, viewport);
        }
    } else if (auto const axis = begin_axis_drag(gizmo, camera, pixel, viewport)) {
        return start_drag(*axis, tool);
    }
    return {};
}

std::optional<XMFLOAT3> LevelTransformGesture::drag_delta(Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport,
                                                          bool snap_transform) const {
    auto const snap = [&](float const value, float const step) { return snap_transform ? std::round(value / step) * step : value; };
    auto const scale_delta = [&](float const factor_delta) {
        auto const min_delta = snap_transform ? -0.9F : -0.99F;
        return XMFLOAT3{std::max(min_delta, snap(factor_delta, 0.1F)), 0.0F, 0.0F};
    };
    if (auto const* rotation = std::get_if<RotationDrag>(&move_->constraint)) {
        auto const angle = rotation_drag_angle(*rotation, move_->object_start, camera, pixel, viewport);
        return angle ? std::optional{XMFLOAT3{snap(*angle, 15.0F), 0.0F, 0.0F}} : std::nullopt;
    }
    if (auto const* uniform = std::get_if<UniformScaleDrag>(&move_->constraint)) {
        return scale_delta((uniform->start_y - pixel.y) / 74.0F);
    }
    auto const stored_delta = [](FXMVECTOR delta) {
        XMFLOAT3 result{};
        XMStoreFloat3(&result, delta);
        return result;
    };
    if (auto const* axis = std::get_if<AxisDrag>(&move_->constraint)) {
        auto const distance = axis_drag_distance(*axis, move_->object_start, camera, pixel, viewport);
        if (!distance) {
            return std::nullopt;
        }
        if (move_->tool == TransformTool::Scale) {
            return scale_delta(*distance / move_->span_m);
        }
        return stored_delta(XMLoadFloat3(&axis->direction) * snap(*distance, 0.25F));
    }
    auto const& plane = std::get<PlaneDrag>(move_->constraint);
    auto const  hit = viewport_plane_point(camera, pixel, viewport, move_->object_start, plane.normal);
    if (!hit) {
        return std::nullopt;
    }
    auto const offset = XMLoadFloat3(&*hit) - XMLoadFloat3(&plane.start);
    auto const x = XMLoadFloat3(&plane.x);
    auto const z = XMLoadFloat3(&plane.z);
    auto const step = [&](FXMVECTOR axis) { return snap(XMVectorGetX(XMVector3Dot(offset, axis)), .25F); };
    return stored_delta(x * step(x) + z * step(z));
}

std::optional<LevelTransformGesture::Preview> LevelTransformGesture::update(Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport,
                                                                            bool snap, bool local) const {
    if (!move_) {
        return std::nullopt;
    }
    auto const delta = drag_delta(camera, pixel, viewport, snap);
    if (!delta || !distinct_drag_delta(*delta, preview_ ? preview_->delta : XMFLOAT3{})) {
        return std::nullopt;
    }
    Preview result{.document = move_->before,
                   .entity = move_->entity,
                   .axis = active_axis(),
                   .tool = move_->tool,
                   .delta = *delta,
                   .factor = 1.0F + delta->x};
    XMStoreFloat3(&result.world, XMLoadFloat3(&move_->object_start) + XMLoadFloat3(&*delta));
    if (!distinct_drag_delta(*delta, {})) {
        return result;
    }
    auto const space = local ? scene::TransformSpace::Local : scene::TransformSpace::World;
    switch (result.tool) {
        case TransformTool::Move:
            scene::set_world_position(result.document, result.entity, result.world);
            break;
        case TransformTool::Rotate:
            scene::rotate_entity(result.document, result.entity, *result.axis, delta->x, space);
            break;
        case TransformTool::Scale: {
            std::array factors{result.factor, result.factor, result.factor};
            if (result.axis) {
                factors.fill(1.0F);
                factors[*result.axis] = result.factor;
            }
            scene::scale_entity(result.document, result.entity, {factors[0], factors[1], factors[2]}, space);
            break;
        }
        default:
            break;
    }
    return result;
}

void LevelTransformGesture::accept(Preview preview) { preview_ = std::move(preview); }

std::optional<LevelDocument> LevelTransformGesture::finish(bool cancel) {
    std::optional<LevelDocument> document;
    if (!cancel && changed()) {
        document = std::move(preview_->document);
    }
    preview_.reset();
    move_.reset();
    return document;
}
} // namespace tajs::editor
