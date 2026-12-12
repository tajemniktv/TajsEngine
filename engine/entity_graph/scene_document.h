#pragma once

#include "engine/entity_graph/entity_graph.h"

#include <utility>

namespace tajs::scene {
struct Bounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

struct NavigationBake {
    std::uint64_t              source_key = 0;
    std::vector<std::uint32_t> column_starts{};
    std::vector<float>         heights{};
};

// World-space bake volume and explicit areas omitted from navigation. Exclusion
// volumes affect navigation only; they do not alter collision geometry.
struct NavigationSettings {
    Bounds                        bounds{};
    float                         cell_m = .25F;
    float                         agent_height_m = 1.8F;
    float                         agent_radius_m = .3F;
    float                         step_m = .3F;
    float                         slope_degrees = 45.F;
    std::vector<Bounds>           exclusions{};
    std::optional<NavigationBake> bake{};
};

struct TerrainFoliageInstance {
    EntityId        id = 0;
    EntityId        terrain = 0;
    assets::AssetId mesh{};
    float           x_m = 0, z_m = 0;
    float           yaw = 0;
    float           scale = 1;

    bool operator==(TerrainFoliageInstance const&) const = default;
};

inline constexpr std::size_t maximum_scene_foliage = 16'384U;

struct SceneDocument : EntityWorld {
    SceneDocument() = default;
    explicit SceneDocument(EntityWorld graph) : EntityWorld(std::move(graph)) {}

    EntityId                            active_camera = 0;
    EntityId                            active_environment = 0;
    EntityId                            active_sun = 0;
    std::vector<TerrainFoliageInstance> foliage{};
    std::optional<NavigationSettings>   navigation{};
};

void validate_active_components(SceneDocument const& document);
void validate_scene_foliage(SceneDocument const& document);
std::vector<assets::AssetId> graph_asset_references(SceneDocument const& document);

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
