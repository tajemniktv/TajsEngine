#pragma once

#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace tajs::renderer {
// Source and group are local to one immutable camera publication. Each
// range reduces all placements of one source/group to a single GPU vote.
struct PageCandidate {
    DirectX::XMFLOAT3 minimum;
    unsigned          source;
    DirectX::XMFLOAT3 maximum;
    unsigned          group;
    float             refine_below_w;
    unsigned          resident;
};

struct PageRange {
    unsigned first, count;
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
    static constexpr unsigned capacity = 65535; // One dispatch group per distinct page.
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
