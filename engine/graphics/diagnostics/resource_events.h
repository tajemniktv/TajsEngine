#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <dxgi.h>
#include <cstdint>
#include <mutex>
#include <memory>
#include <wrl/client.h>

namespace tajs::graphics {
class ResourceAllocator;
void advance_allocator_frame(ResourceAllocator& owner);
std::shared_ptr<ResourceAllocator> initialize_resource_accounting(ID3D12Device& device, IDXGIAdapter& adapter);
[[nodiscard]] GpuMemorySnapshot sample_gpu_memory(ID3D12Device& device, std::optional<VideoMemoryBudget> local,
                                                  std::optional<VideoMemoryBudget> nonlocal);
void set_streaming_allocation_limit(ID3D12Device& device, std::uint64_t bytes);
void set_residency_policy(ID3D12Device& device, ResidencyPolicy const& policy);
// Borrowed for the native device lifetime. All wrappers share one admission gate.
std::mutex& admission_mutex(ID3D12Device& device);
void record_admission(ID3D12Device& device, AdmissionResult result, std::uint64_t requested, std::uint64_t growth, bool complete);
void record_residency_denial(ID3D12Device& device, MemorySubsystem group, AdmissionResult result);
void track_retirement_hold(ID3D12Resource& resource, bool acquire) noexcept;
class Device;
[[nodiscard]] ID3D12Heap* extend_texture_tiles(Device& device, ID3D12Resource& resource, unsigned previous, unsigned count,
                                               MemorySubsystem subsystem, ResidencyShortfall& shortfall);
enum class AllocationMode { Required, ExistingBlock, Dedicated, ExistingTiles };
// First upload only. Ordinary buffers have no tile ranges.
[[nodiscard]] unsigned reserved_buffer_tiles(ID3D12Resource& resource) noexcept;
void map_reserved_buffer(ID3D12CommandQueue& queue, ID3D12Resource& resource) noexcept;
HRESULT allocate_resource(ID3D12Device& device, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                          D3D12_CLEAR_VALUE const* clear, wchar_t const* name, MemorySubsystem subsystem, AllocationMode mode,
                          Microsoft::WRL::ComPtr<ID3D12Resource>& resource, AdmissionResult* denial);
[[nodiscard]] std::uint64_t resource_diagnostics_id(ID3D12Resource& resource) noexcept;
void record_resource_retirement(ID3D12Resource& resource, std::uint64_t recording_id, std::uint64_t fence_value,
                                std::uint64_t queue_id) noexcept;
} // namespace tajs::graphics
