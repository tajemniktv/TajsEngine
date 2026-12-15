#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <span>
#include <vector>

namespace tajs::graphics {
class Device;

struct StaticBufferUpload {
    std::span<std::byte const> bytes;
    D3D12_RESOURCE_STATES      final_state = D3D12_RESOURCE_STATE_COMMON;
    wchar_t const*             name = nullptr;
    MemorySubsystem            subsystem = MemorySubsystem::General;
    // Optional fresh, unpublished COMMON buffer admitted by the caller.
    ID3D12Resource* destination = nullptr;
    // Optional immutable predecessor in final_state. Allocate a distinct
    // same-size buffer and copy the prefix and suffix around this edit.
    ID3D12Resource* predecessor = nullptr;
    std::size_t     offset = 0;
    // Append borrowed spans after bytes in the same staging range. All
    // source ranges are consumed synchronously before command submission.
    std::span<std::span<std::byte const> const> additional{};
};

// Enqueues one ordered copy batch on the direct queue and returns destinations in request order.
std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> upload_static_buffers(Device& device, std::span<StaticBufferUpload const> requests);
} // namespace tajs::graphics
