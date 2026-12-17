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
    std::shared_ptr<MeshPageSet const>           pages{};
    std::shared_ptr<std::vector<unsigned> const> source_triangles{};

    bool source_caster = false;

    bool operator==(MeshChoice const&) const = default;
};

struct MeshLodSelection {
    std::vector<MeshChoice>          choices;
    MeshLodStatus                    status;
    std::vector<MeshPageUploadRange> uploads;
    bool                             retry_admission = false;
};

bool needs_mesh_lods(FrameOptions const& options);
bool mesh_lod_candidate(scene::EvaluatedStaticMeshSection const& section);
void apply_mesh_lods(scene::RenderWorldSnapshot& world, std::span<MeshChoice const> choices);

// An interactive selection covers a bounded turn about a fixed eye. The
// owning renderer discards it on publication or a change to selection inputs.
struct MeshLodWindow {
    static constexpr float turn_radians = .125F;
    scene::Camera          camera;
    unsigned               width, height;
    float                  error_pixels;
    unsigned               budget_kib;
    bool                   clusters;
    bool                   gpu_geometry = false;
    bool                   mapped_shadows = false;

    bool covers(scene::Camera const& next, unsigned w, unsigned h, FrameOptions const& options) const;
};

class MeshLodCache {
public:
    MeshLodCache() = default;
    explicit MeshLodCache(RenderResources* resources) : resources_(resources) {}
    MeshLodSelection select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                            FrameOptions const& options, std::span<MeshChoice const> previous = {}, float turn_radians = 0.F);

private:
    struct Entry {
        assets::StaticMeshLods                                    lods;
        std::vector<std::shared_ptr<assets::ClusteredMesh const>> clusters;
        std::shared_ptr<std::vector<unsigned> const>              source_triangles;
        bool                                                      generated = false;
        bool                                                      seen = false;
    };
    std::unordered_map<assets::MeshAsset const*, Entry> entries_;
    MeshPageCache                                       pages_;
    RenderResources*                                    resources_ = nullptr;
};
} // namespace tajs::renderer
