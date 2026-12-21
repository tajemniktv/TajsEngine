#pragma once

#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace tajs::renderer {
struct PageCandidate {
    DirectX::XMFLOAT3 minimum;
    DirectX::XMFLOAT3 maximum;
};

// Source and group are local to one immutable camera publication. Each
// range reduces all placements of one source/group to a single GPU vote.
struct PageRange {
    unsigned first, count;
    unsigned source, group;
    float    refine_below_w;
    unsigned resident;
};

struct MeshPageRequest {
    unsigned source, group, level;
    float    priority;
};

// Cumulative per viewport. A batch has one disposition even if admission
// retries it. Replacing its publication rejects an outstanding batch without
// waiting for the recording. CPU and GPU counts are unique source/group
// requests per selection, before admission or full-forest expansion.
struct PageDemandStats {
    std::uint64_t issued = 0, accepted = 0, expired = 0, superseded = 0, invalid = 0;
    std::uint64_t age_frames = 0, maximum_age_frames = 0;
    std::uint64_t cpu_requests = 0, gpu_requests = 0;
};

struct PageFeedback {
    // Three queued frames plus one preparation boundary. The oldest
    // slot can complete in begin(), after that frame already selected.
    static constexpr unsigned max_age_frames = 4;
    std::uint64_t             issued_frame = 0;
    bool                      unresolved = false;
    // Keep the input table, GPU votes and readback within the prior worst-case
    // per-publication footprint. The number of placements and distinct pages
    // can now trade space without depending on the dispatch dimensions.
    static constexpr std::size_t bytes = 5U * 1024U * 1024U;
    static constexpr std::size_t range_bytes = sizeof(PageRange) + 2 * sizeof(MeshPageRequest);
    static std::optional<std::size_t> remaining_after_source(std::size_t remaining, std::size_t groups, std::size_t placements) {
        if (groups > remaining / range_bytes)
            return std::nullopt;
        remaining -= groups * range_bytes;
        if (groups && placements > remaining / sizeof(PageCandidate) / groups)
            return std::nullopt;
        return remaining - groups * placements * sizeof(PageCandidate);
    }
    using Pose = std::array<float, 6>;
    std::optional<Pose>                    pose;
    std::vector<PageCandidate>             candidates;
    std::vector<PageRange>                 ranges;
    bool                                   continuous = false;
    std::vector<MeshPageRequest>           requests, missing;
    Microsoft::WRL::ComPtr<ID3D12Resource> metadata, output, readback;
    bool                                   pending = false, ready = false, unavailable = false;
};
} // namespace tajs::renderer
