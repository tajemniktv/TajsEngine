#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>

namespace tajs::graphics::test_hooks {
// Fail one required allocation in this subsystem on this thread and device.
void fail_required_allocation(ID3D12Device& device, MemorySubsystem subsystem, unsigned matches_before_failure) noexcept;
// Clear the fault and report whether it was still armed.
bool clear_required_allocation_fault() noexcept;
} // namespace tajs::graphics::test_hooks
