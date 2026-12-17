#pragma once

#include "engine/scene/render_world.h"

#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>

namespace tajs::editor {
struct OutlinerEntry {
    std::size_t object;
    unsigned    depth;
};

std::vector<OutlinerEntry> scene_outliner(scene::EntityWorld const& document);

struct ViewportScene {
    std::optional<scene::SceneDocument> preview;
    std::vector<std::uint8_t>           hidden;

    [[nodiscard]] bool is_hidden(std::size_t object) const { return object < hidden.size() && hidden[object] != 0U; }

    [[nodiscard]] scene::SceneDocument const& document(scene::SceneDocument const& authored) const { return preview ? *preview : authored; }
};

std::vector<std::uint8_t> hidden_graph_entities(scene::EntityWorld const& graph, std::unordered_set<scene::EntityId> const& hidden);
ViewportScene viewport_scene(scene::SceneDocument const& authored, std::unordered_set<scene::EntityId> const& hidden,
                             scene::EntityId preview_camera = 0);

void orbit_camera(scene::Camera& camera, DirectX::XMFLOAT3 pivot, float yaw, float pitch);
float scroll_camera(scene::Camera& camera, float speed, float vertical, float horizontal, bool adjust_speed);

scene::EntityId pick_object(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, float x, float y, float width,
                            float height, std::optional<unsigned>* primitive = nullptr, DirectX::XMFLOAT3* position = nullptr,
                            scene::EvaluatedStaticMeshSection const* edit_surface = nullptr, bool select_foliage = true);
DirectX::XMFLOAT3 placement_target(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, DirectX::XMFLOAT2 pixel,
                                   DirectX::XMFLOAT2 viewport, float distance, bool& surface);
DirectX::XMFLOAT3 placement_translation(scene::Bounds const& bounds, DirectX::XMFLOAT3 target, bool surface);
scene::EntityId pick_terrain(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, DirectX::XMFLOAT2 pixel,
                             DirectX::XMFLOAT2 viewport, std::unordered_set<scene::EntityId> const& targets,
                             std::span<scene::EvaluatedStaticMeshSection const> edit_surfaces, DirectX::XMFLOAT3& position);
scene::Bounds entity_bounds(scene::RenderWorldSnapshot const& world, scene::EntityWorld const& document,
                            scene::EntityTransforms const& transforms, std::size_t entity);
std::optional<DirectX::XMFLOAT3> viewport_plane_point(scene::Camera const& camera, DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport,
                                                      DirectX::XMFLOAT3 point, DirectX::XMFLOAT3 normal);
std::wstring wide(std::string_view text);
std::string utf8(std::wstring_view text);
} // namespace tajs::editor
