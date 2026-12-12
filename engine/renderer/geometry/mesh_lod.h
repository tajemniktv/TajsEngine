#pragma once

#include "engine/assets/mesh_detail.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/geometry/mesh_pages.h"
#include "engine/scene/render_world.h"

#include <unordered_map>

namespace tajs::renderer {
struct MeshLodStatus {
    MeshPageStatus paging;
    std::size_t    eligible_sections = 0;
    std::size_t    coarsened_sections = 0;
    std::size_t    source_triangles = 0;
    std::size_t    rendered_triangles = 0;
    std::size_t    derived_bytes = 0;
    std::size_t    cluster_instances = 0;
    double         maximum_error_pixels = 0;
};

struct MeshChoice {
    assets::MeshAsset const*                     source = nullptr;
    scene::EntityId                              id = 0;
    unsigned                                     primitive = 0;
    unsigned                                     level = 0;
    std::shared_ptr<assets::MeshAsset const>     mesh;
    std::shared_ptr<assets::ClusteredMesh const> clusters;

    bool operator==(MeshChoice const&) const = default;
};

struct MeshLodSelection {
    std::vector<MeshChoice> choices;
    MeshLodStatus           status;
};

bool needs_mesh_lods(FrameOptions const& options);
bool mesh_lod_candidate(scene::EvaluatedStaticMeshSection const& section);
void apply_mesh_lods(scene::RenderWorldSnapshot& world, std::span<MeshChoice const> choices);

class MeshLodCache {
public:
    MeshLodSelection select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                            FrameOptions const& options, std::span<MeshChoice const> previous = {});

private:
    struct Entry {
        assets::StaticMeshLods                                    lods;
        std::vector<std::shared_ptr<assets::ClusteredMesh const>> clusters;
        bool                                                      generated = false;
        bool                                                      seen = false;
    };
    std::unordered_map<assets::MeshAsset const*, Entry> entries_;
    MeshPageCache                                       pages_;
};
} // namespace tajs::renderer
