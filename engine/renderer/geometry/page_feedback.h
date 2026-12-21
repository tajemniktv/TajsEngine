#pragma once

#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <optional>
#include <vector>

namespace tajs::renderer {
// Source and group are local to one immutable camera publication. One
// output slot per placement avoids races between placements of a source.
struct PageCandidate {
    DirectX::XMFLOAT3 minimum;
    unsigned          source;
    DirectX::XMFLOAT3 maximum;
    unsigned          group;
    float             refine_below_w;
    unsigned          resident;
};

struct MeshPageRequest {
    unsigned source, group, level;
    float    priority;
};

struct PageFeedback {
    static constexpr unsigned capacity = 4096; // 64 KiB of request records.
    using Pose = std::array<float, 6>;
    std::optional<Pose>                    pose;
    std::vector<PageCandidate>             candidates;
    std::vector<MeshPageRequest>           requests, missing;
    Microsoft::WRL::ComPtr<ID3D12Resource> metadata, output, readback;
    bool                                   pending = false, ready = false, unavailable = false;
};
} // namespace tajs::renderer
