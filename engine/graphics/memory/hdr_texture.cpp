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

namespace tajs::graphics {
namespace {
using core::LinearImage;
using DirectX::PackedVector::HALF;
using DirectX::PackedVector::XMConvertFloatToHalfStream;
using DirectX::PackedVector::XMConvertHalfToFloatStream;

constexpr unsigned components = 4U;
constexpr auto     half_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr auto     full_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr float    max_half = 65'504.0F;

DXGI_FORMAT choose_format(LinearImage const& image) {
    if (image.width == 0U || image.height == 0U || image.width > max_texture_2d_extent || image.height > max_texture_2d_extent ||
        image.pixels.size() != static_cast<std::size_t>(image.width) * image.height * components) {
        throw std::invalid_argument("HDR texture dimensions must match the number of RGBA float samples.");
    }
    float peak = 0.0F;
    for (float const sample : image.pixels) {
        if (!std::isfinite(sample)) {
            throw std::invalid_argument("The HDR texture contains non-finite samples.");
        }
        peak = std::max(peak, std::abs(sample));
    }
    return peak <= max_half ? half_format : full_format;
}

LinearImage reduce(LinearImage const& source) {
    unsigned const width = std::max(1U, source.width / 2U);
    unsigned const height = std::max(1U, source.height / 2U);
    LinearImage    result{
        .width = width, .height = height, .pixels = std::vector<float>(static_cast<std::size_t>(width) * height * components)};
    double const area = static_cast<double>(source.width) * static_cast<double>(source.height);
    for (unsigned y = 0U; y < height; ++y) {
        unsigned const top = y * source.height;
        unsigned const bottom = top + source.height;
        for (unsigned x = 0U; x < width; ++x) {
            unsigned const                 left = x * source.width;
            unsigned const                 right = left + source.width;
            std::array<double, components> sum{};
            for (unsigned sy = top / height; sy * height < bottom; ++sy) {
                unsigned const covered_y = std::min(bottom, (sy + 1U) * height) - std::max(top, sy * height);
                for (unsigned sx = left / width; sx * width < right; ++sx) {
                    unsigned const covered_x = std::min(right, (sx + 1U) * width) - std::max(left, sx * width);
                    double const   cover = static_cast<double>(covered_x) * static_cast<double>(covered_y);
                    auto const     base = (static_cast<std::size_t>(sy) * source.width + sx) * components;
                    for (unsigned c = 0U; c < components; ++c) {
                        sum[c] += cover * source.pixels[base + c];
                    }
                }
            }
            auto const base = (static_cast<std::size_t>(y) * width + x) * components;
            for (unsigned c = 0U; c < components; ++c) {
                result.pixels[base + c] = static_cast<float>(sum[c] / area);
            }
        }
    }
    return result;
}

void stage_mip(ID3D12Resource& upload, D3D12_PLACED_SUBRESOURCE_FOOTPRINT const& layout, LinearImage const& image,
               DXGI_FORMAT const format) {
    constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
    void*                 mapped = nullptr;
    check(upload.Map(0U, &no_read, &mapped), "Map HDR texture staging");
    auto*      destination = static_cast<std::byte*>(mapped) + layout.Offset;
    auto const row_samples = static_cast<std::size_t>(image.width) * components;
    for (unsigned y = 0U; y < image.height; ++y) {
        auto const* source = image.pixels.data() + y * row_samples;
        auto*       row = destination + static_cast<std::size_t>(y) * layout.Footprint.RowPitch;
        if (format == half_format) {
            auto* half_row = reinterpret_cast<HALF*>(row);
            static_cast<void>(XMConvertFloatToHalfStream(half_row, sizeof(HALF), source, sizeof(float), row_samples));
        } else {
            static_cast<void>(std::ranges::copy(std::as_bytes(std::span(source, row_samples)), row));
        }
    }
    std::size_t const row_bytes = row_samples * (format == half_format ? sizeof(HALF) : sizeof(float));
    auto const        last_row = static_cast<std::size_t>(image.height - 1U) * layout.Footprint.RowPitch;
    D3D12_RANGE const written{.Begin = layout.Offset, .End = layout.Offset + last_row + row_bytes};
    upload.Unmap(0U, &written);
}
} // namespace

SampledTexture upload_hdr_texture(Device& device, LinearImage const& image, wchar_t const* name) {
    auto const format = choose_format(image);
    auto const levels = static_cast<unsigned>(std::bit_width(std::max(image.width, image.height)));
    auto&      native = device.native();
    auto resource = create_texture_2d(native, image.width, image.height, format, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST,
                                      nullptr, name, MemorySubsystem::Scene, levels);
    auto const                                                             description = resource->GetDesc();
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, max_texture_mip_levels> layouts{};
    UINT64                                                                 bytes = 0U;
    native.GetCopyableFootprints(&description, 0U, levels, 0U, layouts.data(), nullptr, nullptr, &bytes);
    if (bytes == UINT64_MAX) {
        throw std::length_error("The HDR texture upload is too large.");
    }
    auto const staging = device.stage_upload(bytes);

    stage_mip(*staging.Get(), layouts[0U], image, format);
    auto const* parent = &image;
    LinearImage generated;
    for (unsigned mip = 1U; mip < levels; ++mip) {
        generated = reduce(*parent);
        stage_mip(*staging.Get(), layouts[mip], generated, format);
        parent = &generated;
    }

    ID3D12Resource* references[] = {staging.Get(), resource.Get()};
    device.retain_upload_targets(references);
    auto& list = device.begin();
    for (unsigned mip = 0U; mip < levels; ++mip) {
        D3D12_TEXTURE_COPY_LOCATION const source{
            .pResource = staging.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = layouts[mip]};
        D3D12_TEXTURE_COPY_LOCATION const destination{
            .pResource = resource.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = mip};
        list.CopyTextureRegion(&destination, 0U, 0U, 0U, &source, nullptr);
    }
    Device::transition(list, *resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, SampledTexture::read_state);
    device.submit(false);
    return {.resource = std::move(resource), .srv_format = format, .mip_levels = levels};
}

SampledTexture upload_hdr_texture_mips(Device& device, std::span<LinearImage const> images, wchar_t const* name) {
    if (images.empty() || images.size() > max_texture_mip_levels) {
        throw std::invalid_argument("An authored HDR mip chain must be nonempty.");
    }
    auto       format = choose_format(images.front());
    auto const max_levels = static_cast<std::size_t>(std::bit_width(std::max(images.front().width, images.front().height)));
    if (images.size() > max_levels) {
        throw std::invalid_argument("An authored HDR mip chain has too many levels.");
    }
    for (std::size_t mip = 1; mip < images.size(); ++mip) {
        if (images[mip].width != std::max(1U, images[mip - 1].width / 2U) ||
            images[mip].height != std::max(1U, images[mip - 1].height / 2U)) {
            throw std::invalid_argument("Authored HDR mip dimensions must halve at every level.");
        }
        if (choose_format(images[mip]) == full_format) {
            format = full_format;
        }
    }
    unsigned const levels = static_cast<unsigned>(images.size());
    auto&          native = device.native();
    auto           resource = create_texture_2d(native, images[0].width, images[0].height, format, D3D12_RESOURCE_FLAG_NONE,
                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, name, MemorySubsystem::Scene, levels);
    auto const     description = resource->GetDesc();
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, max_texture_mip_levels> layouts{};
    UINT64                                                                 bytes = 0;
    native.GetCopyableFootprints(&description, 0, levels, 0, layouts.data(), nullptr, nullptr, &bytes);
    if (bytes == UINT64_MAX) {
        throw std::length_error("The authored HDR mip upload is too large.");
    }
    auto const staging = device.stage_upload(bytes);
    for (unsigned mip = 0; mip < levels; ++mip) {
        stage_mip(*staging.Get(), layouts[mip], images[mip], format);
    }
    ID3D12Resource* references[]{staging.Get(), resource.Get()};
    device.retain_upload_targets(references);
    auto& list = device.begin();
    for (unsigned mip = 0; mip < levels; ++mip) {
        D3D12_TEXTURE_COPY_LOCATION const source{
            .pResource = staging.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = layouts[mip]};
        D3D12_TEXTURE_COPY_LOCATION const destination{
            .pResource = resource.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = mip};
        list.CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    }
    Device::transition(list, *resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, SampledTexture::read_state);
    device.submit(false);
    return {.resource = std::move(resource), .srv_format = format, .mip_levels = levels};
}

LinearImage read_hdr_texture(Device& device, ID3D12Resource& resource, D3D12_RESOURCE_STATES const current_state, unsigned const mip) {
    auto const description = resource.GetDesc();
    if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || static_cast<UINT>(description.DepthOrArraySize) != 1U ||
        description.SampleDesc.Count != 1U || (description.Format != half_format && description.Format != full_format) ||
        mip >= description.MipLevels) {
        throw std::invalid_argument("HDR readback requires a valid RGBA16F or RGBA32F 2D texture mip with one sample per pixel.");
    }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64                             bytes = 0U;
    auto&                              native = device.native();
    native.GetCopyableFootprints(&description, mip, 1U, 0U, &layout, nullptr, nullptr, &bytes);
    if (bytes == UINT64_MAX) {
        throw std::invalid_argument("The HDR texture mip has no valid readback layout.");
    }
    auto const  row_samples = static_cast<std::size_t>(layout.Footprint.Width) * components;
    LinearImage image{.width = layout.Footprint.Width,
                      .height = layout.Footprint.Height,
                      .pixels = std::vector<float>(row_samples * layout.Footprint.Height)};
    auto const  readback = create_buffer(native, bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, L"Linear HDR readback",
                                         MemorySubsystem::Readback);

    auto&      list = device.begin();
    bool const needs_transition = (current_state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0;
    if (needs_transition) {
        Device::transition(list, resource, current_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    D3D12_TEXTURE_COPY_LOCATION const source{
        .pResource = &resource, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = mip};
    D3D12_TEXTURE_COPY_LOCATION const destination{
        .pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = layout};
    list.CopyTextureRegion(&destination, 0U, 0U, 0U, &source, nullptr);
    if (needs_transition) {
        Device::transition(list, resource, D3D12_RESOURCE_STATE_COPY_SOURCE, current_state);
    }
    device.submit();

    void*             mapped = nullptr;
    D3D12_RANGE const range{.Begin = layout.Offset, .End = bytes};
    check(readback->Map(0U, &range, &mapped), "Map linear HDR readback");
    auto const* read_start = static_cast<std::byte const*>(mapped) + layout.Offset;
    for (unsigned y = 0U; y < image.height; ++y) {
        auto*       destination_row = image.pixels.data() + y * row_samples;
        auto const* source_row = read_start + static_cast<std::size_t>(y) * layout.Footprint.RowPitch;
        if (description.Format == half_format) {
            auto const* half_row = reinterpret_cast<HALF const*>(source_row);
            static_cast<void>(XMConvertHalfToFloatStream(destination_row, sizeof(float), half_row, sizeof(HALF), row_samples));
        } else {
            auto const samples = std::as_writable_bytes(std::span(destination_row, row_samples));
            static_cast<void>(std::ranges::copy(std::span(source_row, samples.size()), samples.begin()));
        }
    }
    constexpr D3D12_RANGE no_write{.Begin = 0U, .End = 0U};
    readback->Unmap(0U, &no_write);
    return image;
}
} // namespace tajs::graphics
