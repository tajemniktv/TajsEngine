#include "engine/graphics/memory/hdr_texture.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <span>
#include <stdexcept>
#include <utility>

namespace tajs::graphics
    {
    namespace
        {
        using platform::LinearImage;
        using DirectX::PackedVector::HALF;
        using DirectX::PackedVector::XMConvertFloatToHalfStream;
        using DirectX::PackedVector::XMConvertHalfToFloatStream;

        constexpr unsigned components  = 4U;
        constexpr auto     half_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        constexpr auto     full_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        constexpr float    max_half    = 65'504.0F;

        DXGI_FORMAT choose_format(const LinearImage & image)
            {
            if (image . width == 0U || image . height == 0U ||
                image . width > max_texture_2d_extent || image . height > max_texture_2d_extent ||
                image . pixels . size() != static_cast <std::size_t>(image . width) * image . height * components)
                {
                throw std::invalid_argument("HDR texture dimensions must match the number of RGBA float samples.");
                }
            float peak = 0.0F;
            for (const float sample : image . pixels)
                {
                if (!std::isfinite(sample))
                    {
                    throw std::invalid_argument("The HDR texture contains non-finite samples.");
                    }
                peak = std::max(peak, std::abs(sample));
                }
            return peak <= max_half ? half_format : full_format;
            }

        LinearImage reduce(const LinearImage & source)
            {
            const unsigned width  = std::max(1U, source . width / 2U);
            const unsigned height = std::max(1U, source . height / 2U);
            LinearImage    result{width, height, std::vector <float>(static_cast <std::size_t>(width) * height * components)};
            const double   area = static_cast <double>(source . width) * static_cast <double>(source . height);
            for (unsigned y = 0U; y < height; ++y)
                {
                const unsigned top    = y * source . height;
                const unsigned bottom = top + source . height;
                for (unsigned x = 0U; x < width; ++x)
                    {
                    const unsigned left  = x * source . width;
                    const unsigned right = left + source . width;
                    std::array < double, components > sum{};
                    for (unsigned sy = top / height; sy * height < bottom; ++sy)
                        {
                        const unsigned covered_y = std::min(bottom, (sy + 1U) * height) - std::max(top, sy * height);
                        for (unsigned sx = left / width; sx * width < right; ++sx)
                            {
                            const unsigned covered_x = std::min(right, (sx + 1U) * width) - std::max(left, sx * width);
                            const double   cover     = static_cast <double>(covered_x) * static_cast <double>(covered_y);
                            const auto     base      = (static_cast <std::size_t>(sy) * source . width + sx) * components;
                            for (unsigned c = 0U; c < components; ++c)
                                {
                                sum[c] += cover * source . pixels[base + c];
                                }
                            }
                        }
                    const auto base = (static_cast <std::size_t>(y) * width + x) * components;
                    for (unsigned c = 0U; c < components; ++c)
                        {
                        result . pixels[base + c] = static_cast <float>(sum[c] / area);
                        }
                    }
                }
            return result;
            }

        void stage_mip(
                ID3D12Resource &                           upload,
                const D3D12_PLACED_SUBRESOURCE_FOOTPRINT & layout,
                const LinearImage &                        image,
                DXGI_FORMAT                                format
                )
            {
            const D3D12_RANGE no_read{0U, 0U};
            void *            mapped = nullptr;
            check(upload . Map(0U, &no_read, &mapped), "Map HDR texture staging");
            auto *     destination = static_cast <std::byte *>(mapped) + layout . Offset;
            const auto row_samples = static_cast <std::size_t>(image . width) * components;
            for (unsigned y = 0U; y < image . height; ++y)
                {
                const auto * source = image . pixels . data() + y * row_samples;
                auto *       row    = destination + static_cast <std::size_t>(y) * layout . Footprint . RowPitch;
                if (format == half_format)
                    {
                    XMConvertFloatToHalfStream(reinterpret_cast <HALF *>(row), sizeof(HALF), source, sizeof(float), row_samples);
                    }
                else
                    {
                    static_cast <void>(std::ranges::copy(std::as_bytes(std::span(source, row_samples)), row));
                    }
                }
            const std::size_t row_bytes = row_samples * (format == half_format ? sizeof(HALF) : sizeof(float));
            const auto        last_row  = static_cast <std::size_t>(image . height - 1U) * layout . Footprint . RowPitch;
            const D3D12_RANGE written{layout . Offset, layout . Offset + last_row + row_bytes};
            upload . Unmap(0U, &written);
            }
        } // namespace

    SampledTexture upload_hdr_texture(Device & device, const LinearImage & image, const wchar_t * name)
        {
        const auto format   = choose_format(image);
        const auto levels   = static_cast <unsigned>(std::bit_width(std::max(image . width, image . height)));
        auto &     native   = device . native();
        auto       resource = create_texture_2d(
                                          native,
                                          image . width,
                                          image . height,
                                          format,
                                          D3D12_RESOURCE_FLAG_NONE,
                                          D3D12_RESOURCE_STATE_COPY_DEST,
                                          nullptr,
                                          name,
                                          levels
                                         );
        const auto                                                            description = resource -> GetDesc();
        std::array <D3D12_PLACED_SUBRESOURCE_FOOTPRINT, max_texture_mip_levels> layouts{};
        UINT64                                                                bytes = 0U;
        native . GetCopyableFootprints(&description, 0U, levels, 0U, layouts . data(), nullptr, nullptr, &bytes);
        if (bytes == UINT64_MAX)
            {
            throw std::length_error("The HDR texture upload is too large.");
            }
        auto staging = device . stage_upload(bytes);

        stage_mip(*staging . Get(), layouts[0U], image, format);
        const auto * parent = &image;
        LinearImage  generated;
        for (unsigned mip = 1U; mip < levels; ++mip)
            {
            generated = reduce(*parent);
            stage_mip(*staging . Get(), layouts[mip], generated, format);
            parent = &generated;
            }

        ID3D12Resource * references[] = {staging . Get(), resource . Get()};
        device . retain_upload_targets(references);
        auto & list = device . begin();
        for (unsigned mip = 0U; mip < levels; ++mip)
            {
            const D3D12_TEXTURE_COPY_LOCATION source{
                    .pResource = staging . Get(),
                    .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                    .PlacedFootprint = layouts[mip]
                    };
            const D3D12_TEXTURE_COPY_LOCATION destination{
                    .pResource = resource . Get(),
                    .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                    .SubresourceIndex = mip
                    };
            list . CopyTextureRegion(&destination, 0U, 0U, 0U, &source, nullptr);
            }
        Device::transition(list, *resource . Get(), D3D12_RESOURCE_STATE_COPY_DEST, SampledTexture::read_state);
        device . submit(false, false);
        return {std::move(resource), format, levels};
        }

    LinearImage read_hdr_texture(Device & device, ID3D12Resource & resource, D3D12_RESOURCE_STATES current_state, unsigned mip)
        {
        const auto description = resource . GetDesc();
        if (description . Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || description . DepthOrArraySize != UINT16{1U} ||
            description . SampleDesc . Count != 1U || (description . Format != half_format && description . Format != full_format) ||
            mip >= description . MipLevels)
            {
            throw std::invalid_argument("HDR readback requires a valid RGBA16F or RGBA32F 2D texture mip with one sample per pixel.");
            }
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT64                             bytes  = 0U;
        auto &                             native = device . native();
        native . GetCopyableFootprints(&description, mip, 1U, 0U, &layout, nullptr, nullptr, &bytes);
        if (bytes == UINT64_MAX)
            {
            throw std::invalid_argument("The HDR texture mip has no valid readback layout.");
            }
        const auto  row_samples = static_cast <std::size_t>(layout . Footprint . Width) * components;
        LinearImage image{
                layout . Footprint . Width,
                layout . Footprint . Height,
                std::vector <float>(row_samples * layout . Footprint . Height)
                };
        auto readback = create_buffer(native, bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, L"Linear HDR readback");

        auto &     list             = device . begin();
        const bool needs_transition = (current_state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0;
        if (needs_transition)
            {
            Device::transition(list, resource, current_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            }
        const D3D12_TEXTURE_COPY_LOCATION source{
                .pResource = &resource,
                .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                .SubresourceIndex = mip
                };
        const D3D12_TEXTURE_COPY_LOCATION destination{
                .pResource = readback . Get(),
                .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                .PlacedFootprint = layout
                };
        list . CopyTextureRegion(&destination, 0U, 0U, 0U, &source, nullptr);
        if (needs_transition)
            {
            Device::transition(list, resource, D3D12_RESOURCE_STATE_COPY_SOURCE, current_state);
            }
        device . submit();

        void *            mapped = nullptr;
        const D3D12_RANGE range{layout . Offset, bytes};
        check(readback -> Map(0U, &range, &mapped), "Map linear HDR readback");
        const auto * read_start = static_cast <const std::byte *>(mapped) + layout . Offset;
        for (unsigned y = 0U; y < image . height; ++y)
            {
            auto *       destination_row = image . pixels . data() + y * row_samples;
            const auto * source_row      = read_start + static_cast <std::size_t>(y) * layout . Footprint . RowPitch;
            if (description . Format == half_format)
                {
                XMConvertHalfToFloatStream(
                                           destination_row,
                                           sizeof(float),
                                           reinterpret_cast <const HALF *>(source_row),
                                           sizeof(HALF),
                                           row_samples
                                          );
                }
            else
                {
                const auto samples = std::as_writable_bytes(std::span(destination_row, row_samples));
                static_cast <void>(std::ranges::copy(std::span(source_row, samples . size()), samples . begin()));
                }
            }
        const D3D12_RANGE no_write{0U, 0U};
        readback -> Unmap(0U, &no_write);
        return image;
        }
    } // namespace tajs::graphics
