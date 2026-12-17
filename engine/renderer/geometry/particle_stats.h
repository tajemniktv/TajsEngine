#pragma once
#include <cstddef>
#include <optional>
#include <string_view>

namespace tajs::renderer {
enum class ParticleRoute { None, Gpu, CpuExact, CpuMixed, CpuLayer, CpuMesh, CpuBudget };

struct ParticleInstanceStatus {
    ParticleRoute         route = ParticleRoute::None;
    unsigned              count = 0;
    bool                  generated = false;
    bool                  async_compute = false;
    std::size_t           uploaded_bytes = 0, storage_bytes = 0;
    std::optional<double> generation_ms{};
    [[nodiscard]] bool exact_cpu_placements() const { return route != ParticleRoute::Gpu; }
};

constexpr std::string_view particle_route_name(ParticleRoute route) {
    switch (route) {
        case ParticleRoute::None:
            return "none";
        case ParticleRoute::Gpu:
            return "gpu";
        case ParticleRoute::CpuExact:
            return "cpu_exact";
        case ParticleRoute::CpuMixed:
            return "cpu_mixed";
        case ParticleRoute::CpuLayer:
            return "cpu_layer";
        case ParticleRoute::CpuMesh:
            return "cpu_mesh";
        case ParticleRoute::CpuBudget:
            return "cpu_budget";
    }
    return "unknown";
}
} // namespace tajs::renderer
