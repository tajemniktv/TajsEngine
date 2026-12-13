#pragma once

#include "engine/core/image_pixels.h"
#include "engine/graphics/memory/gpu_memory.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <span>
#include <vector>

namespace tajs::graphics {
class Device;

struct SampledTextureUpload {
    DXGI_FORMAT                       format;
    std::span<core::TextureMip const> mips;
    std::span<std::uint8_t const>     bytes;
    wchar_t const*                    name = nullptr;
    MemorySubsystem                   subsystem = MemorySubsystem::General;
};

struct SampledTexture {
    static constexpr D3D12_RESOURCE_STATES read_state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    DXGI_FORMAT                            srv_format = DXGI_FORMAT_UNKNOWN;
    unsigned                               mip_levels = 0;

    void write_srv(ID3D12Device& device, D3D12_CPU_DESCRIPTOR_HANDLE destination) const;
};

// Enqueues copies of resident textures in request order on the direct queue.
std::vector<SampledTexture> upload_sampled_textures(Device& device, std::span<SampledTextureUpload const> requests);
// Upload just the finer prefix. The direct queue copies the immutable resident
// suffix into the new backing. A denied allocation leaves the old SRV usable.
[[nodiscard]] SampledTexture promote_sampled_texture(Device& device, SampledTextureUpload const& prefix, SampledTexture const& resident);
} // namespace tajs::graphics
