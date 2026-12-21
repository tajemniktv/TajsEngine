#pragma once

#include "engine/assets/mesh_detail.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/geometry/geometry_demand.h"
#include "engine/renderer/geometry/mesh_pages.h"
#include "engine/scene/render_world.h"

#include <optional>
#include <unordered_map>

namespace tajs::renderer {
struct MeshLodStatus {
    // Empty only before the first geometry publication.
    std::optional<GeometryDemand> demand;
    bool                          pose_reused = false;
    bool                          resident_instances = false;
    std::size_t                   replacement_bytes = 0;
    std::size_t                   coverage_index_bytes = 0;
    MeshPageStatus                paging;
    std::size_t                   eligible_sections = 0;
    std::size_t                   coarsened_sections = 0;
    std::size_t                   source_triangles = 0;
    std::size_t                   rendered_triangles = 0;
    std::size_t                   derived_bytes = 0;
    std::size_t                   cluster_instances = 0;
    double                        maximum_error_pixels = 0;
    double                        maximum_error_m = 0;
};

// Derived from the frame planner. Ray publication may span several captures.
struct MeshReaderRequest {
    bool                        rays = false;
    bool                        shadow_maps = false;
    graphics::ResidencyPressure pressure{};
    PageFeedback const*         feedback = nullptr;
    std::span<unsigned const>   terrain_levels{};
    [[nodiscard]] GeometryDemand demand(FrameOptions const& options) const { return geometry_demand(options, shadow_maps, rays); }
};

struct MeshChoice {
    assets::MeshAsset const* source = nullptr;
    // Every section has a logical owner, even when it needs no replacement.
    scene::EvaluatedSurfaceKey                   key{};
    assets::TerrainChunkGeometry const*          terrain = nullptr;
    unsigned                                     level = 0;
    std::shared_ptr<assets::MeshAsset const>     mesh;
    std::shared_ptr<assets::ClusteredMesh const> clusters;
    std::shared_ptr<MeshPageSet const>           pages{};
    std::shared_ptr<std::vector<unsigned> const> source_triangles{};

    // A single retained source may satisfy either request or both.
    std::optional<GeometryCuts> cuts;
    [[nodiscard]] bool retains_source() const { return cuts && cuts->uses(GeometryCut::Source) && cuts->uses(GeometryCut::Selected); }

    [[nodiscard]] std::size_t row_count() const { return (pages ? pages->size() : 1U) + retains_source(); }
    void apply_row(scene::EvaluatedStaticMeshSection& row, std::size_t index) const;
    bool operator==(MeshChoice const&) const = default;
};

// Offsets address the expanded source order. The permutation maps each
// source's caster and camera rows to the actual published instance slots.
struct GeometryRowLayout {
    std::vector<unsigned> offsets, destinations, dynamic_rows;
    // Packed dynamic section order to sorted dirty-row order, including page aliases.
    std::vector<unsigned>                      dynamic_slots;
    std::vector<std::pair<unsigned, unsigned>> swaps;
    bool                                       grouped = false;

    std::span<unsigned const> rows(std::size_t source) const {
        auto const first = offsets.at(source);
        return std::span(destinations).subspan(first, offsets.at(source + 1) - first);
    }
};
struct MeshLodSelection {
    std::shared_ptr<PageFeedback>            feedback;
    std::vector<MeshChoice>                  choices;
    std::shared_ptr<GeometryRowLayout const> layout;
    MeshLodStatus                            status;
    std::vector<MeshPageUploadRange>         uploads;
    bool                                     retry_admission = false;
    graphics::ResidencyShortfall             shortfall{};
};

inline constexpr std::size_t dense_instance_threshold = 4096;
inline constexpr std::size_t mesh_page_backing_limit = 128U * 1024U * 1024U;

// Independent VB and IB alignment, including the immutable broadcast layout.
std::size_t exact_mesh_backing(assets::MeshAsset const& mesh);
float geometry_transform_scale(DirectX::FXMMATRIX transform);
float geometry_focal_pixels(scene::Camera const& camera, unsigned width, unsigned height);
bool needs_mesh_lods(FrameOptions const& options);
bool mesh_lod_candidate(scene::EvaluatedStaticMeshSection const& section, GeometryRouting* rejected = nullptr);
void apply_mesh_lods(scene::RenderWorldSnapshot& world, std::span<MeshChoice const> choices);

// Interactive GPU selection covers a bounded turn and translation. The
// owning renderer discards it on publication or a change to selection inputs.
struct MeshLodWindow {
    static constexpr float turn_radians = .125F;
    static constexpr float translation_m = .125F;
    scene::Camera          camera;
    unsigned               width, height;
    float                  error_pixels;
    unsigned               budget_kib;
    bool                   clusters;
    bool                   gpu_geometry = false;
    bool                   mapped_shadows = false;
    bool                   view_independent = false;
    float                  path_mesh_error_m = 0;
    bool                   recover_mesh_detail = true;
    bool                   match_camera_geometry = false;

    bool covers(scene::Camera const& next, unsigned w, unsigned h, FrameOptions const& options, bool shadow_maps = false) const;
};

class MeshLodCache {
public:
    MeshLodCache() = default;
    explicit MeshLodCache(RenderResources* resources) : resources_(resources) {}
    MeshLodSelection select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                            FrameOptions const& options, std::span<MeshChoice const> previous = {}, float turn_radians = 0.F,
                            bool interactive = false, MeshReaderRequest readers = {});
    bool cooks_ready() const { return pages_.cooks_ready(); }
    void retire_unused() {
        if (resources_)
            pages_.retire_unused(*resources_);
    }

private:
    struct InstanceSource {
        std::shared_ptr<assets::MeshAsset const>     source;
        std::shared_ptr<assets::ClusteredMesh const> draws;
        float                                        error = 0;
        bool                                         checked_coverage = false, published = false;
        std::shared_ptr<std::vector<unsigned> const> position_indices;
    };
    bool select_instances(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                          unsigned detail_kib, MeshLodSelection& result);
    std::unordered_map<assets::MeshAsset const*, InstanceSource> instance_sources_;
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
