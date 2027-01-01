#pragma once

#include "engine/renderer/geometry/mesh_displacement.h"
#include "engine/scene/render_world.h"

#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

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

// Source queries borrow the current World. An immutable product from
// the last render can be reused only after matching the full input key.
struct PickWorld {
    PickWorld(scene::RenderWorldSnapshot const& source, renderer::MeshDisplacementCache::Snapshot products = {})
        : world(source), displacement(std::move(products)) {}
    scene::RenderWorldSnapshot const&         world;
    renderer::MeshDisplacementCache::Snapshot displacement;
};

scene::EntityId pick_object(PickWorld const& input, scene::Camera const& camera, float x, float y, float width, float height,
                            std::optional<unsigned>* primitive = nullptr, DirectX::XMFLOAT3* position = nullptr,
                            scene::EvaluatedStaticMeshSection const* edit_surface = nullptr, bool select_foliage = true);
DirectX::XMFLOAT3 placement_target(PickWorld const& input, scene::Camera const& camera, DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport,
                                   float distance, bool& surface);
DirectX::XMFLOAT3 placement_translation(scene::Bounds const& bounds, DirectX::XMFLOAT3 target, bool surface);
scene::EntityId pick_terrain(PickWorld const& input, scene::Camera const& camera, DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport,
                             std::unordered_set<scene::EntityId> const&         targets,
                             std::span<scene::EvaluatedStaticMeshSection const> edit_surfaces, DirectX::XMFLOAT3& position);
// The authored subtree is stable between selection changes. Its visible
// sections and their bounds belong to the pose published by this viewport.
class SelectionOutline {
public:
    SelectionOutline() = default;
    explicit SelectionOutline(scene::Bounds fixed) : bounds_(fixed) {}
    SelectionOutline(scene::EntityWorld const& document, scene::EntityTransforms const& transforms, std::size_t entity);

    void update(scene::RenderWorldSnapshot const& world, std::span<std::uint8_t const> hidden);
    [[nodiscard]] std::optional<scene::Bounds> const& bounds() const { return bounds_; }

private:
    std::size_t                                        entity_ = 0;
    std::unordered_set<scene::EntityId>                members_;
    std::vector<std::pair<std::size_t, scene::Bounds>> markers_;
    scene::Bounds                                      fallback_{};
    std::weak_ptr<scene::AnimationLayout const>        layout_;
    std::vector<std::size_t>                           rows_;
    std::optional<scene::Bounds>                       bounds_;
};

std::optional<DirectX::XMFLOAT3> viewport_plane_point(scene::Camera const& camera, DirectX::XMFLOAT2 pixel, DirectX::XMFLOAT2 viewport,
                                                      DirectX::XMFLOAT3 point, DirectX::XMFLOAT3 normal);
std::wstring wide(std::string_view text);
std::string utf8(std::wstring_view text);
} // namespace tajs::editor
