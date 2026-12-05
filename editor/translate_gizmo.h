#pragma once

#include "engine/renderer/frame/viewport_overlay.h"
#include "engine/scene/document.h"

#include <optional>
#include <vector>

namespace tajs::editor {

struct TranslateGizmo {
    struct Axis {
        DirectX::XMFLOAT3 direction;
        std::optional<DirectX::XMFLOAT2> tip;
    };

    DirectX::XMFLOAT3 origin;
    DirectX::XMFLOAT2 center;
    std::array<Axis, 3> axes;
};

struct TranslateConstraint {
    unsigned axis;
    DirectX::XMFLOAT3 direction;
    DirectX::XMFLOAT3 normal;
    float start_distance;
};

std::optional<TranslateGizmo> make_translate_gizmo(const scene::Camera &camera, DirectX::FXMMATRIX world,
                                                    DirectX::XMFLOAT2 viewport, bool use_local_axes);
std::optional<TranslateConstraint> begin_axis_drag(const TranslateGizmo &gizmo, const scene::Camera &camera,
                                                   DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport);
std::optional<DirectX::XMFLOAT3> translate_on_axis(const TranslateConstraint &constraint, DirectX::XMFLOAT3 origin,
                                                const scene::Camera &camera, DirectX::XMFLOAT2 pixel,
                                                DirectX::XMFLOAT2 viewport);
bool hit_gizmo_center(const TranslateGizmo &gizmo, DirectX::XMFLOAT2 pixel);
void draw_translate_gizmo(const TranslateGizmo &gizmo, DirectX::XMFLOAT2 viewport,
                          std::optional<unsigned> active_axis, std::vector<renderer::OverlayTriangle> &triangles);
void draw_view_orientation(const scene::Camera &camera, DirectX::XMFLOAT2 viewport,
                           std::vector<renderer::OverlayTriangle> &triangles);

} // namespace tajs::editor
