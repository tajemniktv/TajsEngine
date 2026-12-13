#pragma once

#include "engine/core/diagnostics/diagnostics.h"
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace tajs::graphics {
class Device;
}
namespace tajs::renderer {
inline constexpr unsigned                                   ray_counter_count = 21;
inline constexpr unsigned                                   reflection_request_counter = 18;
inline constexpr unsigned                                   reflection_query_counter = 19;
inline constexpr std::array<char const*, ray_counter_count> ray_counter_names{"Ray.NearestQueries",
                                                                              "Ray.AnyHitQueries",
                                                                              "Ray.BoundsTests",
                                                                              "Ray.TriangleTests",
                                                                              "Ray.AlphaRejections",
                                                                              "Ray.TlasVisits",
                                                                              "Ray.BlasVisits",
                                                                              "Ray.CandidateHits",
                                                                              "Path.Samples",
                                                                              "Path.Steps",
                                                                              "Path.SurfaceContinuations",
                                                                              "Path.VolumeScatters",
                                                                              "Path.RouletteTerminations",
                                                                              "Ray.TlasStackHighWater",
                                                                              "Ray.BlasStackHighWater",
                                                                              "Path.DirectCandidates",
                                                                              "Path.DirectReuseProposals",
                                                                              "Path.DirectVisibilityQueries",
                                                                              "Reflection.EligibleRays",
                                                                              "Reflection.IssuedRays",
                                                                              "Ray.CounterOverflow"};

struct RayCounterResult {
    diagnostics::Status status = diagnostics::Status::NotRecorded;
    bool                requested = false;
    bool                instrumented = false;
    bool                overflow = false;
    // Optional row-major mask. Bits 0..5: eligible, uniform, issued, valid
    // history, redistribution enabled, protected. Bits 16..31: UNORM priority.
    std::vector<std::uint32_t>                   reflection_allocation;
    std::array<std::uint32_t, ray_counter_count> values{};
};

// Opt-in atomics deliberately change the shader's cost. These are diagnostic
// variants, never interchangeable with baseline timing or vendor HW counters.
class DiagnosticBuffer {
public:
    DiagnosticBuffer(graphics::Device& device, std::span<std::byte const> initial);
    void begin(ID3D12GraphicsCommandList& list) const;
    void resolve(ID3D12GraphicsCommandList& list) const;
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS address() const { return counters_->GetGPUVirtualAddress(); }
    void read_into(std::span<std::byte> destination, std::span<std::byte> tail = {}) const;

private:
    std::size_t                            bytes_;
    Microsoft::WRL::ComPtr<ID3D12Resource> counters_, initial_, readback_;
};

class RayCounters : public DiagnosticBuffer {
public:
    explicit RayCounters(graphics::Device& device, unsigned mask_pixels = 0);
    [[nodiscard]] unsigned mask_pixels() const { return mask_pixels_; }
    [[nodiscard]] RayCounterResult read() const;

private:
    unsigned mask_pixels_;
};
} // namespace tajs::renderer
