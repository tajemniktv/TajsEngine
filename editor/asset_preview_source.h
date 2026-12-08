#pragma once

#include "engine/platform/image.h"
#include "engine/scene/render_world.h"

#include <unordered_set>
#include <variant>

namespace tajs::editor {
using AssetPreviewSource = std::variant<platform::RgbaImage, scene::RenderWorldSnapshot>;

std::vector<assets::AssetId> asset_preview_dependencies(assets::AssetDatabase const& database, assets::AssetId id);
scene::RenderWorldSnapshot build_composition_preview(scene::EntityWorld const& graph, assets::AssetDatabase const& database,
                                                     std::unordered_set<scene::EntityId> const& hidden = {},
                                                     scene::AnimationSystem*                    animation = nullptr);
// Thumbnails fit in a square. Document images keep the source aspect ratio.
AssetPreviewSource build_asset_preview(assets::AssetDatabase const& database, assets::AssetId id, unsigned extent, bool square,
                                       std::unordered_set<scene::EntityId> const& hidden = {});
} // namespace tajs::editor
