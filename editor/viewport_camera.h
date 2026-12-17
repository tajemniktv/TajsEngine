#pragma once

#include "engine/core/asset_id.h"
#include "engine/entity_graph/entity_graph.h"

#include <filesystem>

namespace tajs::editor {
// Only the free editor pose belongs to the local user. Clipping and projection
// still come from scene framing, and preview cameras never write their pose.
struct ViewportCameraStore {
    std::filesystem::path root;
    assets::AssetId       project;

    bool restore(assets::AssetId scene_id, scene::Camera& camera) const noexcept;
    void save(assets::AssetId scene_id, scene::Camera const& camera) const noexcept;
};
} // namespace tajs::editor
