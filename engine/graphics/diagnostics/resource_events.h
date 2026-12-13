#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <cstdint>
#include <mutex>

namespace tajs::graphics {
HRESULT initialize_resource_accounting(ID3D12Device& device);
[[nodiscard]] GpuMemorySnapshot sample_gpu_memory(ID3D12Device& device, std::optional<VideoMemoryBudget> local,
                                                  std::optional<VideoMemoryBudget> nonlocal);
// Borrowed for the native device lifetime. All wrappers share one admission gate.
std::mutex& admission_mutex(ID3D12Device& device);
void record_admission(ID3D12Device& device, AdmissionResult result, std::uint64_t requested, std::uint64_t growth, bool complete);
void track_retirement_hold(ID3D12Resource& resource, bool acquire) noexcept;
void track_resource(ID3D12Device& device, ID3D12Resource& resource, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE heap,
                    wchar_t const* name, MemorySubsystem subsystem) noexcept;
[[nodiscard]] std::uint64_t resource_diagnostics_id(ID3D12Resource& resource) noexcept;
void record_resource_retirement(ID3D12Resource& resource, std::uint64_t recording_id, std::uint64_t fence_value,
                                std::uint64_t queue_id) noexcept;
} // namespace tajs::graphics
