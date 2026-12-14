#pragma once

#include "engine/scene/document.h"

#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <vector>

namespace tajs::assets {
class AssetDatabase;
}

namespace tajs::scene {
// Immutable, CPU-only query surface baked from the current authored collision
// geometry. Paths are floor positions at cell centers in world metres.
class NavigationSurface {
public:
    [[nodiscard]] std::vector<DirectX::XMFLOAT3> path(DirectX::XMFLOAT3 start, DirectX::XMFLOAT3 goal) const;
    [[nodiscard]] std::size_t sample_count() const { return samples_.size(); }
    // Triangle/box column visits charged to the bake budget. Loading a persisted surface does no raster work.
    [[nodiscard]] std::size_t raster_column_visits() const { return raster_column_visits_; }
    [[nodiscard]] std::vector<DirectX::XMFLOAT3> sample_positions(std::size_t limit) const;

private:
    friend class NavigationMesh;
    friend class RecastNavigation;
    friend NavigationSurface bake_navigation(SceneDocument const&, assets::AssetDatabase const&, NavigationSettings const&,
                                             std::stop_token);
    friend NavigationSurface ensure_navigation(SceneDocument&, assets::AssetDatabase const&, std::stop_token);
    friend std::optional<NavigationSurface> current_navigation(SceneDocument const&, assets::AssetDatabase const&);

    NavigationSurface() = default;

    struct Sample {
        std::uint32_t column;
        float         height;
        bool operator==(Sample const&) const = default;
    };

    NavigationSettings         settings_{};
    std::size_t                raster_column_visits_ = 0;
    unsigned                   columns_ = 0, rows_ = 0;
    std::vector<std::uint32_t> column_starts_{};
    std::vector<Sample>        samples_{};
};

[[nodiscard]] NavigationSurface bake_navigation(SceneDocument const& level, assets::AssetDatabase const& database,
                                                NavigationSettings const& settings, std::stop_token stop = {});
void validate_navigation_settings(NavigationSettings const& settings);
[[nodiscard]] std::optional<NavigationSurface> current_navigation(SceneDocument const& level, assets::AssetDatabase const& database);
// Reuses the persisted bake only when the resolved collision source and settings
// still match. Mutates the document when an invalidated bake must be rebuilt.
[[nodiscard]] NavigationSurface ensure_navigation(SceneDocument& level, assets::AssetDatabase const& database, std::stop_token stop = {});
} // namespace tajs::scene
