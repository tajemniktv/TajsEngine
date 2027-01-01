#pragma once

#include "engine/scene/render_world.h"

#include <unordered_map>

namespace tajs::renderer {
struct MeshDisplacementStatus {
    std::size_t requested_sections = 0;
    std::size_t displaced_sections = 0;
    std::size_t source_triangles = 0;
    std::size_t displaced_triangles = 0;
    std::size_t derived_bytes = 0;
};

class MeshDisplacementCache {
public:
    MeshDisplacementStatus apply(scene::RenderWorldSnapshot& world);

private:
    struct Key {
        std::shared_ptr<assets::MeshAsset const> source;
        assets::TextureBinding                   height;
        float                                    scale_m;
        unsigned                                 steps;
        bool                                     recessed;
        std::array<float, 9>                     linear_transform;

        bool operator==(Key const&) const = default;
    };
    struct Hash {
        std::size_t operator()(Key const& key) const noexcept;
    };
    std::unordered_map<Key, std::shared_ptr<assets::MeshAsset const>, Hash> entries_;
};
} // namespace tajs::renderer
