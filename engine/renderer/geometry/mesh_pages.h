#pragma once

#include "engine/assets/mesh_pages.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/scene/render_world.h"

#include <unordered_map>

namespace tajs::renderer {
struct MeshLodSelection;

struct MeshPageStatus {
    std::size_t pages = 0;
    std::size_t requested = 0;
    std::size_t resident = 0;
    std::size_t over_budget = 0;
    std::size_t resident_bytes = 0;
    std::size_t fallback_bytes = 0;
    std::size_t loads = 0;
};

class MeshPageCache {
public:
    void select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                FrameOptions const& options, MeshLodSelection& result);

private:
    struct Entry {
        std::shared_ptr<assets::MeshAsset const>     original;
        assets::MeshPageHierarchy                    hierarchy;
        std::vector<double>                          errors;
        std::vector<std::uint8_t>                    resident;
        std::vector<std::uint8_t>                    requested;
        std::shared_ptr<assets::MeshAsset const>     assembled;
        std::shared_ptr<assets::ClusteredMesh const> clustered;
        unsigned                                     level = 0;
        bool                                         seen = false;
    };
    std::unordered_map<assets::MeshAsset const*, Entry> entries_;
};
} // namespace tajs::renderer
