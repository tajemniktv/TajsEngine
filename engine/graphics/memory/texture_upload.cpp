#include "engine/graphics/memory/texture_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>
#include <utility>

namespace tajs::graphics
    {
    namespace
        {
        struct StagedTexture
            {
            std::array <D3D12_PLACED_SUBRESOURCE_FOOTPRINT, max_texture_mip_levels> layouts{};
            };

        assets::TextureProductSettings product_settings(SampledTextureUpload const & request)
            {
            auto const space = request . color_space == TextureColorSpace::Srgb ?
                                   assets::TextureColorSpace::SRgb :
                                   assets::TextureColorSpace::Linear;
            return {.color_space = space, .compression = request . compression, .generate_mips = request . generate_mips};
            }

        DXGI_FORMAT shader_format(assets::TextureProductSettings const settings)
            {
            using enum assets::TextureCompression;
            if (settings . color_space != assets::TextureColorSpace::Linear && settings . color_space != assets::TextureColorSpace::SRgb)
                {
                throw std::invalid_argument("Texture products require an effective linear or sRGB color space.");
                }
            bool const srgb = settings . color_space == assets::TextureColorSpace::SRgb;
            switch (settings . compression)
                {
                case None:
                    return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
                case BC1:
                    return srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
                case BC3:
                    return srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
                case BC5:
                    if (srgb)
                        {
                        throw std::invalid_argument("BC5 requires linear two-channel data.");
                        }
                    return DXGI_FORMAT_BC5_UNORM;
                case BC7:
                    return srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
                }
            throw std::invalid_argument("Unknown texture compression format.");
            }

        void validate_product(assets::TextureProduct const & product)
            {
            if (product . mips . empty() || product . mips . size() > max_texture_mip_levels)
                {
                throw std::invalid_argument("Invalid mip count in a sampled texture product.");
                }
            auto       width  = product . mips . front() . width;
            auto       height = product . mips . front() . height;
            if (auto const levels = product . settings . generate_mips ? static_cast <unsigned>(std::bit_width(std::max(width, height))) : 1U;
                width == 0U || height == 0U || width > max_texture_2d_extent || height > max_texture_2d_extent ||
                product . mips . size() != levels)
                {
                throw std::invalid_argument("Invalid extent or mip policy in a sampled texture product.");
                }
            if (product . settings . compression != assets::TextureCompression::None && (width % 4U != 0U || height % 4U != 0U))
                {
                throw std::invalid_argument("Block compression requires texture width and height divisible by four.");
                }
            std::size_t end = 0U;
            for (auto const & mip : product . mips)
                {
                auto const bytes = static_cast <std::size_t>(mip . row_bytes) * mip . row_count;
                if (mip . width != width || mip . height != height || mip . row_bytes == 0U || mip . row_count == 0U ||
                    mip . offset != end || bytes > product . bytes . size() - end)
                    {
                    throw std::invalid_argument("Invalid mip layout in a sampled texture product.");
                    }
                end    += bytes;
                width  = std::max(1U, width / 2U);
                height = std::max(1U, height / 2U);
                }
            if (end != product . bytes . size())
                {
                throw std::invalid_argument("Unexpected data after the sampled texture mip chain.");
                }
            }

        void stage_product(std::uint8_t * target, StagedTexture const & staged, assets::TextureProduct const & product)
            {
            for (std::size_t i = 0U; i < product . mips . size(); ++i)
                {
                auto const & mip         = product . mips[i];
                auto const & layout      = staged . layouts[i];
                auto *       destination = target + layout . Offset;
                auto *       source      = product . bytes . data() + mip . offset;
                for (unsigned row = 0U; row < mip . row_count; ++row)
                    {
                    auto const * source_row = source + static_cast <std::size_t>(row) * mip . row_bytes;
                    auto * const target_row = destination + static_cast <std::size_t>(row) * layout . Footprint . RowPitch;
                    static_cast <void>(std::ranges::copy(std::span(source_row, mip . row_bytes), target_row));
                    }
                }
            }
        } // namespace

    DXGI_FORMAT sampled_texture_format(SampledTextureUpload const & request)
        {
        auto const settings = product_settings(request);
        assets::validate_texture_product_input(request . image, settings);
        return shader_format(settings);
        }

    void SampledTexture::write_srv(ID3D12Device & device, D3D12_CPU_DESCRIPTOR_HANDLE const destination) const
        {
        D3D12_SHADER_RESOURCE_VIEW_DESC const view{
                .Format                  = srv_format,
                .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2D               = {.MostDetailedMip = 0U, .MipLevels = mip_levels, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}
                };
        device . CreateShaderResourceView(resource . Get(), &view, destination);
        }

    std::vector <SampledTexture> upload_sampled_texture_products(Device & device, std::span <SampledTextureProductUpload const> const requests)
        {
        if (requests . empty())
            {
            return {};
            }
        std::vector <SampledTexture>   textures;
        std::vector <StagedTexture>    staged;
        std::vector <ID3D12Resource *> keep_alive;
        textures . reserve(requests . size());
        staged . reserve(requests . size());
        keep_alive . reserve(requests . size() + 1U);
        std::uint64_t           total_bytes    = 0U;
        constexpr std::uint64_t placement_alignment{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT};
        constexpr auto          placement_mask = placement_alignment - 1U;
        static_assert(std::has_single_bit(placement_alignment));
        for (auto const & request : requests)
            {
            auto const & product = request . product;
            validate_product(product);
            auto const   format   = shader_format(product . settings);
            auto const & base     = product . mips . front();
            auto const   levels   = static_cast <unsigned>(product . mips . size());
            auto         resource = create_texture_2d(
                                              device . native(),
                                              base . width,
                                              base . height,
                                              format,
                                              D3D12_RESOURCE_FLAG_NONE,
                                              D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr,
                                              request . name,
                                              levels
                                             );
            auto &                                    layout = staged . emplace_back();
            auto const                                desc   = resource -> GetDesc();
            std::array <UINT, max_texture_mip_levels>   rows{};
            std::array <UINT64, max_texture_mip_levels> row_bytes{};
            UINT64                                    bytes = 0U;
            device . native() . GetCopyableFootprints(
                                                      &desc,
                                                      0U,
                                                      levels,
                                                      0U,
                                                      layout . layouts . data(),
                                                      rows . data(),
                                                      row_bytes . data(),
                                                      &bytes
                                                     );
            if (total_bytes > UINT64_MAX - placement_mask)
                {
                throw std::length_error("The sampled texture batch exceeds the upload address range.");
                }
            auto const offset = (total_bytes + placement_mask) & ~placement_mask;
            if (bytes == UINT64_MAX || bytes > UINT64_MAX - offset)
                {
                throw std::length_error("The sampled texture batch exceeds the upload address range.");
                }
            for (unsigned mip = 0U; mip < levels; ++mip)
                {
                if (product . mips[mip] . row_count != rows[mip] || product . mips[mip] . row_bytes != row_bytes[mip])
                    {
                    throw std::invalid_argument("Sampled texture product rows do not match the device texture layout.");
                    }
                layout . layouts[mip] . Offset += offset;
                }
            total_bytes = offset + bytes;
            keep_alive . push_back(resource . Get());
            textures . push_back({.resource = std::move(resource), .srv_format = format, .mip_levels = levels});
            }

        auto const upload = device . stage_upload(total_bytes);
        constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
        void *            mapped = nullptr;
        check(upload -> Map(0U, &no_read, &mapped), "Map texture upload arena");
        for (std::size_t i = 0U; i < requests . size(); ++i)
            {
            stage_product(static_cast <std::uint8_t *>(mapped), staged[i], requests[i] . product);
            }
        D3D12_RANGE const written{.Begin = 0U, .End = total_bytes};
        upload -> Unmap(0U, &written);

        keep_alive . push_back(upload . Get());
        device . retain_upload_targets(keep_alive);
        auto & list = device . begin();
        for (std::size_t i = 0U; i < textures . size(); ++i)
            {
            auto const & texture = textures[i];
            for (unsigned mip = 0U; mip < texture . mip_levels; ++mip)
                {
                D3D12_TEXTURE_COPY_LOCATION const source{
                        .pResource = upload . Get(),
                        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                        .PlacedFootprint = staged[i] . layouts[mip]
                        };
                D3D12_TEXTURE_COPY_LOCATION const destination{
                        .pResource = texture . resource . Get(),
                        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                        .SubresourceIndex = mip
                        };
                list . CopyTextureRegion(&destination, 0U, 0U, 0U, &source, nullptr);
                }
            Device::transition(list, *texture . resource . Get(), D3D12_RESOURCE_STATE_COPY_DEST, SampledTexture::read_state);
            }
        device . submit(false, false);
        return textures;
        }

    std::vector <SampledTexture> upload_sampled_textures(Device & device, std::span <SampledTextureUpload const> const requests)
        {
        if (requests . empty())
            {
            return {};
            }
        auto const                                cache = assets::derived_data_options();
        std::vector <assets::TextureProduct>      products;
        std::vector <SampledTextureProductUpload> uploads;
        products . reserve(requests . size());
        uploads . reserve(requests . size());
        for (auto const & request : requests)
            {
            products . push_back(assets::build_texture_product(request . image, product_settings(request), cache));
            uploads . push_back({.product = products . back(), .name = request . name});
            }
        return upload_sampled_texture_products(device, uploads);
        }
    } // namespace tajs::graphics
