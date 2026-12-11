#pragma once

#include "engine/scene/document.h"

#include <cstddef>
#include <cstdint>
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

private:
    friend NavigationSurface bake_navigation(LevelDocument const&, assets::AssetDatabase const&, NavigationSettings const&);
    friend NavigationSurface ensure_navigation(LevelDocument&, assets::AssetDatabase const&);

    NavigationSurface() = default;

    struct Sample {
        std::uint32_t column;
        float         height;
    };

    NavigationSettings         settings_{};
    unsigned                   columns_ = 0, rows_ = 0;
    std::vector<std::uint32_t> column_starts_{};
    std::vector<Sample>        samples_{};
};

[[nodiscard]] NavigationSurface bake_navigation(LevelDocument const& level, assets::AssetDatabase const& database,
                                                NavigationSettings const& settings);
// Reuses the persisted bake only when the resolved collision source and settings
// still match. Mutates the document when an invalidated bake must be rebuilt.
[[nodiscard]] NavigationSurface ensure_navigation(LevelDocument& level, assets::AssetDatabase const& database);
} // namespace tajs::scene
