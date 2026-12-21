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
    unsigned                          virtual_width = 0, virtual_height = 0, virtual_levels = 0;
};

struct SampledTexture {
    static constexpr D3D12_RESOURCE_STATES read_state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    DXGI_FORMAT                            srv_format = DXGI_FORMAT_UNKNOWN;
    unsigned                               mip_levels = 0;

    unsigned first_mip = 0;
    unsigned mapped_tiles = 0;
    void write_srv(ID3D12Device& device, D3D12_CPU_DESCRIPTOR_HANDLE destination,
                   UINT mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING) const;
};

// Stage on the copy queue when available. Graphics orders shader publication.
std::vector<SampledTexture> upload_sampled_textures(Device& device, std::span<SampledTextureUpload const> requests);
// Upload the finer prefix. Sparse chains grow in place. Replacement chains
// copy the old suffix. Denied admission leaves the old SRV usable.
// On failure, shortfall identifies which readers could free capacity.
[[nodiscard]] SampledTexture promote_sampled_texture(Device& device, SampledTextureUpload const& prefix, SampledTexture const& resident,
                                                     ResidencyShortfall* shortfall = nullptr);
// Upload a contiguous strip of one mip. Keep the partial resource private
// until all bytes are submitted and the final submission completes.
[[nodiscard]] bool upload_mip_strip(Device& device, SampledTextureUpload const& prefix, SampledTexture const& resident,
                                    SampledTexture& partial, std::size_t& offset, std::uint64_t allowance,
                                    ResidencyShortfall* shortfall = nullptr);
} // namespace tajs::graphics
