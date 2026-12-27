#pragma once

#include "engine/assets/mesh_pages.h"
#include "engine/renderer/geometry/page_feedback.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/scene/render_world.h"

#include <array>
#include <string_view>
#include <unordered_map>

namespace tajs::renderer {
struct MeshLodSelection;
struct PendingMeshPage;
struct MeshPageCook;
class RenderResources;
struct RenderMesh;

enum class MeshPageFallback { None, DetailBudget, RowLimit, BackingLimit, Admission, ResidencyPriority };
constexpr std::string_view mesh_page_fallback_name(MeshPageFallback fallback) {
    switch (fallback) {
        case MeshPageFallback::None:
            return "none";
        case MeshPageFallback::DetailBudget:
            return "detail_budget";
        case MeshPageFallback::RowLimit:
            return "page_row_limit";
        case MeshPageFallback::BackingLimit:
            return "committed_byte_limit";
        case MeshPageFallback::Admission:
            return "gpu_admission";
        case MeshPageFallback::ResidencyPriority:
            return "residency_priority";
    }
    return "unknown";
}

struct MeshPageDirectory;
struct MeshPageDraw {
    std::uint64_t                      generation = 0;
    std::shared_ptr<MeshPageDirectory> directory;
    // A view can specialize thresholds without displacing the shared draw.
    std::shared_ptr<MeshPageDraw const> backing;
    float                               projection_scale = 0;
    void apply_to(scene::EvaluatedStaticMeshSection& row) const;
    std::shared_ptr<assets::MeshAsset const>     mesh;
    std::shared_ptr<assets::ClusteredMesh const> clusters;
    std::shared_ptr<std::vector<unsigned> const> source_triangles;
    std::shared_ptr<RenderMesh>                  resource;
    std::size_t                                  committed_bytes = 0;
    std::size_t                                  reserved_tiles = 0;
    std::uint8_t                                 level = 0;
    bool                                         pinned = false;
    bool                                         partial = false;
};
using MeshPageSet = std::vector<std::shared_ptr<MeshPageDraw const>>;
struct MeshPageUploadRange {
    std::size_t source;
    std::size_t group;
    unsigned    level;
    std::size_t staging_offset;
    std::size_t bytes;
};

struct VisibilityUpload {
    std::size_t meshes = 0;
    std::size_t payload_bytes = 0;
    std::size_t header_bytes = 0;
    bool        patched = false;
    unsigned    resident_views = 0;
};

struct MeshPreparation {
    bool   page_patch = false;
    double select_ms = 0;
    double assemble_ms = 0;
    double publish_ms = 0;
};
// Count authored placements once, before pages and shadow rows expand.
struct GeometryRouting {
    std::size_t paged = 0, dense = 0, small_meshes = 0, fragmented = 0, pending = 0, admission = 0, recovered = 0, no_reduction = 0;
    std::size_t terrain = 0, material = 0, topology = 0, dynamic = 0, preselected = 0, fixed_only = 0;
    [[nodiscard]] std::size_t exact() const { return small_meshes + fragmented + pending + admission + recovered + no_reduction; }
    [[nodiscard]] std::size_t specialized() const { return terrain + material + topology + dynamic + preselected + fixed_only; }
    [[nodiscard]] std::size_t total() const { return paged + dense + exact() + specialized(); }
};
inline constexpr std::size_t page_min_triangles = 1024;
struct MeshPageStatus {
    MeshPreparation  preparation;
    GeometryRouting  routing;
    VisibilityUpload visibility{};
    std::size_t      pending_sources = 0;
    std::size_t      watched_pages = 0;
    std::size_t      cpu_requests = 0, gpu_requests = 0;
    unsigned         feedback_age_frames = 0;
    bool             feedback_refresh = false;
    bool             feedback_overflow = false;
    bool             fully_resident = false;
    std::size_t      pages = 0;
    std::size_t      requested = 0;
    std::size_t      admitted = 0; // Detail funded by the payload budget before device publication.
    std::size_t      resident = 0;
    std::size_t      over_budget = 0;
    // Current-view requests using an under-detailed proxy. Speculative
    // misses and placements recovered from the original mesh are excluded.
    std::size_t unmet_pages = 0;
    std::size_t recovery_growth_bytes = 0;
    std::size_t resident_bytes = 0;
    std::size_t partial_pages = 0;
    std::size_t fallback_bytes = 0; // Requested fallback indices only.
    // Bytes of the active publication. Ancestors are a subset, counted in
    // both allocations when the first detail page and pinned page coexist.
    std::size_t                pinned_bytes = 0;
    std::size_t                ancestor_bytes = 0;
    std::size_t                allocation_slack_bytes = 0;
    std::size_t                loads = 0;
    std::size_t                degraded = 0; // Partially funded, still above requested detail level.
    std::size_t                retained = 0; // Detail kept in the hysteresis band.
    std::array<std::size_t, 3> level_counts{};
    double                     target_error_pixels = 0;
    MeshPageFallback           fallback = MeshPageFallback::None;
    std::size_t                requested_bytes = 0;
    std::size_t                committed_bytes = 0;
    std::size_t                reserved_tiles = 0;
    std::size_t                staging_bytes = 0;
    std::size_t                peak_bytes = 0;
    std::size_t                uploads = 0;
    std::size_t                page_rows = 0;
    std::size_t                device_denied = 0;
    std::size_t                row_denied = 0;
    std::size_t                backing_denied = 0;
    std::size_t                live_reuses = 0;
    std::size_t                recycled_buffers = 0;
    std::size_t                spare_bytes = 0;
    std::size_t                cook_hits = 0;
    std::size_t                cached_payload_bytes = 0;
};

class MeshPageCache {
public:
    void select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                FrameOptions const& options, MeshLodSelection& result, RenderResources* resources, float turn_radians, bool interactive,
                bool yield_detail = false, PageFeedback const* feedback = nullptr);
    bool cooks_ready() const;
    void retire_unused(RenderResources& resources);

private:
    std::vector<std::weak_ptr<MeshPageCook>> batch_;
    bool                                     retry_queue_ = false;
    struct Entry {
        // Staging is per group. Retain the immutable packed byte cost
        // separately so an insufficient budget does not repeatedly cook it.
        MeshPageSet              staged_partial;
        std::vector<std::size_t> partial_cost;
        bool mixed(std::size_t i) const { return !staged_partial.empty() && staged_partial[i] != nullptr; }
        std::shared_ptr<MeshPageCook>                    cook;
        std::shared_ptr<MeshPageDirectory>               directory;
        std::shared_ptr<assets::MeshAsset const>         original;
        std::shared_ptr<assets::MeshPageHierarchy const> hierarchy;
        bool                                             gpu_geometry = false;
        float                                            projection_scale = 0;
        float                                            published_scale = 0;
        struct Demand {
            double window = 0;
            double current = 0;
        };
        std::vector<Demand>                          demand;
        std::vector<std::uint8_t>                    resident;
        std::vector<std::uint8_t>                    selected;
        std::shared_ptr<assets::MeshAsset const>     assembled;
        std::shared_ptr<assets::ClusteredMesh const> clustered;
        unsigned                                     level = 0;
        bool                                         seen = false;
        enum class Route { Pages, Recovered, RowLimit };
        Route                              route = Route::Pages;
        std::size_t                        source_order = 0;
        std::size_t                        instances = 0;
        bool                               clusters = false;
        MeshPageSet                        pinned;
        std::shared_ptr<MeshPageSet const> published;
    };
    void publish(Entry& entry, RenderResources& resources, bool clusters, MeshLodSelection& result, std::size_t& alive, std::size_t& growth,
                 std::size_t& feedback_remaining, std::vector<PendingMeshPage>& uploads, bool yield_detail);
    std::unordered_map<assets::MeshAsset const*, Entry> entries_;
    // Recent immutable GPU hierarchy cuts only. Never retain a device resource
    // or a source mesh through this cache. Most recently used first.
    struct RecentCut {
        std::weak_ptr<assets::MeshAsset const> source;
        std::size_t                            group;
        float                                  scale;
        MeshPageDraw                           draw;
        std::size_t                            payload;
    };
    std::vector<RecentCut> recent_;
};
} // namespace tajs::renderer
