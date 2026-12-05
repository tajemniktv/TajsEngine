#pragma once

#include "engine/assets/surface_material.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/image.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <span>
#include <vector>

namespace tajs::graphics
    {
    class Device;

    enum class TextureColorSpace { Linear, Srgb };

    struct SampledTextureUpload
        {
        const platform::RgbaImage & image;
        TextureColorSpace           color_space   = TextureColorSpace::Linear;
        const wchar_t *             name          = nullptr;
        assets::TextureCompression  compression   = assets::TextureCompression::None;
        bool                        generate_mips = true;
        };

    struct SampledTextureProductUpload
        {
        const assets::TextureProduct & product;
        const wchar_t *                name = nullptr;
        };

    struct SampledTexture
        {
        static constexpr D3D12_RESOURCE_STATES read_state =
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

        Microsoft::WRL::ComPtr <ID3D12Resource> resource;
        DXGI_FORMAT                             srv_format = DXGI_FORMAT_UNKNOWN;
        unsigned                                mip_levels = 0;

        void write_srv(ID3D12Device & device, D3D12_CPU_DESCRIPTOR_HANDLE destination) const;
        };

    // Returns the typed SRV format, or rejects a request whose dimensions or color
    // space are incompatible with the authored compression.
    DXGI_FORMAT sampled_texture_format(const SampledTextureUpload & request);

    // Enqueues copies of resident textures in request order on the direct queue.
    std::vector <SampledTexture> upload_sampled_texture_products(Device & device, std::span <const SampledTextureProductUpload> requests);
    std::vector <SampledTexture> upload_sampled_textures(Device & device, std::span <const SampledTextureUpload> requests);
    } // namespace tajs::graphics
