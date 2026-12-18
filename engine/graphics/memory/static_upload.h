#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <span>
#include <vector>

namespace tajs::graphics {
class Device;

struct StaticBufferEdit {
    std::size_t offset, size;
};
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
    // Disjoint sorted destination edits consume the staging stream in
    // order. Empty uses the single offset above.
    std::span<StaticBufferEdit const> edits{};
    // Append borrowed spans after bytes in the same staging range. All
    // source ranges are consumed synchronously before command submission.
    std::span<std::span<std::byte const> const> additional{};
    // Optional direct packing into mapped upload memory for immutable streams.
    std::size_t packed_size = 0;
    void (*pack)(std::span<std::byte> destination, std::span<std::byte const> source) noexcept = nullptr;
    // Fresh table uploads may retain the unused tail of the final allocation
    // block. Only the staged prefix is initialized and may be exposed to readers.
    bool reserve_tail = false;
    [[nodiscard]] std::size_t primary_bytes() const { return pack ? packed_size : bytes.size(); }
};

// Publishes in request order. Fresh copies can run on a dedicated queue
// with a GPU fence before subsequent direct work. Buffers decay to COMMON.
std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> upload_static_buffers(Device& device, std::span<StaticBufferUpload const> requests);
// Publish fresh, independent destinations only after every submission succeeds.
// A single indivisible destination larger than the staging target runs alone.
std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> upload_fresh_buffers(Device& device, std::span<StaticBufferUpload const> requests,
                                                                         std::size_t staging_target = 128U * 1024U * 1024U);
} // namespace tajs::graphics
