#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <stdexcept>
#include <string>

namespace tajs::graphics {
inline constexpr unsigned max_texture_2d_extent = static_cast<unsigned>(D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
inline constexpr unsigned max_texture_mip_levels = static_cast<unsigned>(D3D12_REQ_MIP_LEVELS);

class GpuResourceOutOfMemory final : public std::runtime_error {
public:
    GpuResourceOutOfMemory(D3D12_HEAP_TYPE heap, std::string const& detail) : std::runtime_error(detail), heap_(heap) {}
    [[nodiscard]] D3D12_HEAP_TYPE heap() const noexcept { return heap_; }

private:
    D3D12_HEAP_TYPE heap_;
};

Microsoft::WRL::ComPtr<ID3D12Resource> create_gpu_resource(ID3D12Device& device, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE heap,
                                                           D3D12_RESOURCE_STATES state, D3D12_CLEAR_VALUE const* clear, wchar_t const* name,
                                                           MemorySubsystem subsystem, char const* operation);
D3D12_RESOURCE_DESC buffer_description(std::uint64_t size, D3D12_RESOURCE_FLAGS flags);
Microsoft::WRL::ComPtr<ID3D12Resource> create_buffer(ID3D12Device& device, std::uint64_t size, D3D12_HEAP_TYPE heap,
                                                     D3D12_RESOURCE_STATES state, wchar_t const* name = nullptr,
                                                     MemorySubsystem      subsystem = MemorySubsystem::General,
                                                     D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE);
Microsoft::WRL::ComPtr<ID3D12Resource> create_texture_2d(ID3D12Device& device, unsigned width, unsigned height, DXGI_FORMAT format,
                                                         D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                                                         D3D12_CLEAR_VALUE const* clear = nullptr, wchar_t const* name = nullptr,
                                                         MemorySubsystem subsystem = MemorySubsystem::General, unsigned mip_levels = 1U);
} // namespace tajs::graphics
