#pragma once

#include "engine/renderer/transport/shadow_segment.h"

#include <cstdint>
#include <optional>

namespace tajs::renderer {
// Coordinates address the render grid. Light zero is the first directional
// light. Local and additional directional lights follow in scene order.
struct ShadowReceiverRequest {
    unsigned x, y, light;
    bool operator==(ShadowReceiverRequest const&) const = default;
};

enum class ReceiverSelection : unsigned { NoContribution, Evaluated, Unlit, BackFacing, Suppressed, Disabled };
enum ShadowEvidenceFlag : unsigned {
    MapAttempted = 1U,
    MapCovered = 2U,
    RayIssued = 4U,
    RayBlocked = 8U,
    DeferredMap = 16U,
    ProjectionAttempted = 32U,
    ReceiverProjected = 64U,
    ProjectionAmbiguous = 128U
};

// The visibility and lighting passes write disjoint parts of one record.
// Keep this layout in sync with diagnostics/shadow-receiver.slang.
struct ShadowReceiverSample {
    ShadowReceiverRequest request{};
    unsigned              receiver_count = 0;
    unsigned              receiver_row = 0;
    DirectX::XMFLOAT3     position_m{};
    ReceiverSelection     selection{};
    float                 visibility = 0;
    unsigned              path_count = 0;
    unsigned              flags = 0;
    unsigned              region = 0;
    float                 next_cascade_weight = 0, map_visibility = 0, ray_weight = 0;
    DirectX::XMFLOAT3     origin_m{};
    float                 maximum_m = 0;
    DirectX::XMFLOAT3     direction{};
    unsigned              caster_ray_slot = 0;
    DirectX::XMFLOAT4     comparison{};
    DirectX::XMFLOAT3     bias_m{}, geometric{}, smooth_normal{};
};
static_assert(sizeof(ShadowReceiverSample) == 37U * sizeof(std::uint32_t));

enum class ReceiverSource { Background, Ambiguous, Inactive, Suppressed, Uncovered, Map, Ray };
enum class ReceiverOcclusion { Unknown, Blocked, Clear, Incomplete };
struct ShadowParticipant {
    scene::EntityId entity;
    unsigned        primitive;
    unsigned        page;
    unsigned        lod;
};
struct ShadowReceiverResult {
    ShadowPublication                publication;
    std::uint64_t                    frame_id = 0;
    scene::EntityId                  light_entity = 0;
    ShadowReceiverSample             sample;
    ReceiverSource                   source = ReceiverSource::Background;
    ReceiverOcclusion                ray_result = ReceiverOcclusion::Unknown;
    std::optional<ShadowParticipant> receiver{}, caster{};
    bool                             complete_geometry = false;
};
} // namespace tajs::renderer
