#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <bitset>
#include <d3d12.h>

namespace tajs::graphics {
// Live render readers report only requests denied for lack of capacity.
// No reference to a reader or to its products is retained by the device.
using ResidencyGroups = std::bitset<memory_subsystem_names.size()>;
struct ResidencyDemand {
    ResidencyGroups device;
    ResidencyGroups subsystem;

    void request(MemorySubsystem group, ResidencyShortfall shortfall) {
        auto const index = static_cast<std::size_t>(group);
        device[index] = shortfall == ResidencyShortfall::Device;
        subsystem[index] = shortfall == ResidencyShortfall::Subsystem;
    }

    [[nodiscard]] bool any() const { return device.any() || subsystem.any(); }
};
struct ResidencyPressure {
    ResidencyGroups lower_priority;
    ResidencyGroups background;

    [[nodiscard]] bool yield(MemorySubsystem group) const {
        auto const index = static_cast<std::size_t>(group);
        return lower_priority[index] || background[index];
    }
};

void set_residency_focus(ID3D12Device& device, std::uint64_t reader, bool focused);
void publish_residency_demand(ID3D12Device& device, std::uint64_t reader, ResidencyDemand demand);
[[nodiscard]] ResidencyDemand pending_residency_demand(ID3D12Device& device);
[[nodiscard]] ResidencyPressure residency_pressure(ID3D12Device& device, std::uint64_t reader);
} // namespace tajs::graphics
