#pragma once

#include <cstddef>
#include <cstdint>

namespace tajs::renderer {
struct DirectionalPageStats {
    std::uint64_t coverage_revision = 0;
    unsigned      considered = 0;
    unsigned      rejected = 0;
    unsigned      requested = 0;
    unsigned      ready = 0;
    unsigned      invalid = 0;
    unsigned      redrawn = 0;
    unsigned      pending = 0;
    std::uint64_t bytes = 0;
    bool          complete_depth = false;
    bool          admitted = false;
};

struct LocalShadowPageStats {
    unsigned    resident_pages = 0;
    unsigned    updated_pages = 0;
    unsigned    draw_regions = 0;
    std::size_t mask_bytes = 0;
    unsigned    directional_views = 0;
    unsigned    requested_views = 0;
    unsigned    selected_views = 0;
    unsigned    deferred_views = 0;
    unsigned    missing_views = 0;
    unsigned    over_budget_views = 0;
    unsigned    max_deferred_frames = 0;
    unsigned    unmapped_rows = 0;
    unsigned    shared_rows = 0;
};

enum class LocalShadowSource { Updated, Missing };

struct LocalShadowRequest {
    std::uint64_t     light = 0;
    unsigned          face = 0;
    unsigned          slice = 0;
    std::uint64_t     page_mask = 0;
    unsigned          deferred_frames = 0;
    LocalShadowSource source = LocalShadowSource::Updated;
    bool operator==(LocalShadowRequest const&) const = default;
};

} // namespace tajs::renderer
