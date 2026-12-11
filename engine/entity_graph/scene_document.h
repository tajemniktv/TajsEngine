#pragma once

#include "engine/entity_graph/entity_graph.h"

#include <utility>

namespace tajs::scene {
struct TerrainFoliageInstance {
    EntityId        id = 0;
    EntityId        terrain = 0;
    assets::AssetId mesh{};
    float           x_m = 0, z_m = 0;
    float           yaw = 0;
    float           scale = 1;

    bool operator==(TerrainFoliageInstance const&) const = default;
};

inline constexpr std::size_t maximum_level_foliage = 16'384U;

struct SceneDocument : EntityWorld {
    SceneDocument() = default;
    explicit SceneDocument(EntityWorld graph) : EntityWorld(std::move(graph)) {}

    EntityId                            active_camera = 0;
    EntityId                            active_environment = 0;
    EntityId                            active_sun = 0;
    std::vector<TerrainFoliageInstance> foliage{};
};

// Reusable graphs used the first environment for their standalone preview.
inline void select_graph_environment(SceneDocument& document) {
    document.active_environment = 0;
    for (auto const id : document.entities()) {
        if (document.has<Environment>(id)) {
            document.active_environment = id;
            break;
        }
    }
}
} // namespace tajs::scene
