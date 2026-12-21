#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <limits>

namespace tajs::graphics {
class Device;

struct MemoryDemand {
    std::uint64_t backing;
    std::uint64_t scratch = 0;
};

struct AdmissionDecision {
    AdmissionResult result;
    std::uint64_t   growth;
};

// DXGI usage already includes resident old backing and queued retirements.
// Only add new allocations that must coexist. Unknown budgets preserve the
// normal allocation path, subject to the caller's independent growth cap.
constexpr AdmissionDecision plan_admission(std::optional<VideoMemoryBudget> budget, std::uint64_t cap, MemoryDemand preferred,
                                           std::optional<MemoryDemand> reduced = {}) {
    bool const known = budget && budget->budget_bytes;
    auto const limit = known ? std::min(cap, budget->budget_bytes) : cap;
    auto const available = known ? std::min(cap, budget->budget_bytes - std::min(budget->usage_bytes, budget->budget_bytes)) : cap;
    auto const fits = [](MemoryDemand request, std::uint64_t bytes) {
        return request.backing != 0 && request.backing != std::numeric_limits<std::uint64_t>::max() && request.backing <= bytes &&
               request.scratch <= bytes - request.backing;
    };
    if (fits(preferred, available)) {
        return {known ? AdmissionResult::Preferred : AdmissionResult::Unmeasured, preferred.backing + preferred.scratch};
    }
    if (reduced && fits(*reduced, available)) {
        return {AdmissionResult::Reduced, reduced->backing + reduced->scratch};
    }
    bool const retryable = fits(preferred, limit) || (reduced && fits(*reduced, limit));
    return {retryable ? AdmissionResult::Deferred : AdmissionResult::Impossible, 0};
}

// Optional default-heap resources. A null result requires a correct fallback.
// Device failures and invalid descriptors are not budget failures.
// Tiled mesh pages must be initialized via upload_static_buffers before use.
[[nodiscard]] Microsoft::WRL::ComPtr<ID3D12Resource>
create_optional_resource(Device& device, D3D12_RESOURCE_DESC const& preferred, D3D12_RESOURCE_STATES state, wchar_t const* name,
                         MemorySubsystem subsystem, D3D12_RESOURCE_DESC const* reduced = nullptr, D3D12_CLEAR_VALUE const* clear = nullptr,
                         std::uint64_t* group_remaining = nullptr, bool tiled_mesh_page = false, AdmissionResult* outcome = nullptr);
} // namespace tajs::graphics
