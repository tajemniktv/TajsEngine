#include "engine/graphics/memory/texture_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace tajs::graphics {
namespace {
using Microsoft::WRL::ComPtr;
using platform::RgbaImage;

constexpr unsigned rgba_components = 4;

const auto srgb_to_linear = [] {
    std::array<double, 256> table{};
    for (std::size_t i = 0; i < table.size(); ++i) {
        const double value = static_cast<double>(i) / 255.0;
        table[i] = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    }
    return table;
}();

double encode_srgb(double linear) {
    return 255.0 * (linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055);
}

RgbaImage downsample(const RgbaImage &source, TextureColorSpace color_space) {
    const unsigned width = std::max(1u, source.width / 2);
    const unsigned height = std::max(1u, source.height / 2);
    RgbaImage destination{width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * rgba_components)};
    const bool srgb = color_space == TextureColorSpace::Srgb;
    const double area = static_cast<double>(source.width) * source.height;
    for (unsigned y = 0; y < height; ++y) {
        const unsigned top = y * source.height;
        const unsigned bottom = top + source.height;
        for (unsigned x = 0; x < width; ++x) {
            const unsigned left = x * source.width;
            const unsigned right = left + source.width;
            std::array<double, rgba_components> sum{};
            // Measure source coverage in scaled integer coordinates, including odd-size edge texels.
            for (unsigned sy = top / height; sy * height < bottom; ++sy) {
                const unsigned covered_y = std::min(bottom, (sy + 1) * height) - std::max(top, sy * height);
                for (unsigned sx = left / width; sx * width < right; ++sx) {
                    const unsigned covered_x = std::min(right, (sx + 1) * width) - std::max(left, sx * width);
                    const unsigned weight = covered_x * covered_y;
                    const auto offset = (static_cast<std::size_t>(sy) * source.width + sx) * rgba_components;
                    for (unsigned component = 0; component < rgba_components; ++component) {
                        const auto value = source.pixels[offset + component];
                        sum[component] += weight * (srgb && component < 3 ? srgb_to_linear[value] : value);
                    }
                }
            }
            const auto offset = (static_cast<std::size_t>(y) * width + x) * rgba_components;
            for (unsigned component = 0; component < rgba_components; ++component) {
                const double average = sum[component] / area;
                const double encoded = srgb && component < 3 ? encode_srgb(average) : average;
                destination.pixels[offset + component] = static_cast<std::uint8_t>(std::clamp(std::lround(encoded), 0L, 255L));
            }
        }
    }
    return destination;
}

struct StagedTexture {
    ComPtr<ID3D12Resource> buffer;
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, D3D12_REQ_MIP_LEVELS> layouts{};
};

void validate(const RgbaImage &image) {
    const auto max_extent = static_cast<unsigned>(D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    if (image.width == 0 || image.height == 0 || image.width > max_extent || image.height > max_extent) {
        throw std::invalid_argument("Invalid dimensions for a sampled texture.");
    }
    if (image.pixels.size() != static_cast<std::size_t>(image.width) * image.height * rgba_components) {
        throw std::invalid_argument("Texture dimensions do not match the number of RGBA8 bytes.");
    }
}

StagedTexture stage_mips(ID3D12Device &device, const SampledTexture &texture, const SampledTextureUpload &request) {
    std::vector<RgbaImage> mips;
    mips.reserve(texture.mip_levels - 1);
    for (unsigned i = 1; i < texture.mip_levels; ++i) {
        const auto &parent = mips.empty() ? request.image : mips.back();
        mips.push_back(downsample(parent, request.color_space));
    }

    StagedTexture staged;
    UINT64 bytes = 0;
    const auto description = texture.resource->GetDesc();
    device.GetCopyableFootprints(&description, 0, texture.mip_levels, 0, staged.layouts.data(), nullptr, nullptr, &bytes);
    staged.buffer = create_buffer(device, bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                  L"Texture upload staging");
    const D3D12_RANGE no_read{0, 0};
    void *mapped = nullptr;
    check(staged.buffer->Map(0, &no_read, &mapped), "Map texture upload staging buffer");
    for (unsigned i = 0; i < texture.mip_levels; ++i) {
        const auto &image = i ? mips[i - 1] : request.image;
        const auto &layout = staged.layouts[i];
        auto *target = static_cast<std::uint8_t *>(mapped) + layout.Offset;
        const auto source_pitch = static_cast<std::size_t>(image.width) * rgba_components;
        for (unsigned row = 0; row < image.height; ++row) {
            std::memcpy(target + static_cast<std::size_t>(row) * layout.Footprint.RowPitch,
                        image.pixels.data() + row * source_pitch, source_pitch);
        }
    }
    const D3D12_RANGE written{0, static_cast<SIZE_T>(bytes)};
    staged.buffer->Unmap(0, &written);
    return staged;
}

} // namespace

void SampledTexture::write_srv(ID3D12Device &device, D3D12_CPU_DESCRIPTOR_HANDLE destination) const {
    const D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = srv_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MipLevels = mip_levels}
    };
    device.CreateShaderResourceView(resource.Get(), &view, destination);
}

std::vector<SampledTexture> upload_sampled_textures(Device &device, std::span<const SampledTextureUpload> requests) {
    if (requests.empty()) {
        return {};
    }
    for (const auto &request : requests) {
        validate(request.image);
    }

    std::vector<SampledTexture> textures;
    std::vector<StagedTexture> staged;
    textures.reserve(requests.size());
    staged.reserve(requests.size());
    for (const auto &request : requests) {
        const auto format = request.color_space == TextureColorSpace::Srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                                                                           : DXGI_FORMAT_R8G8B8A8_UNORM;
        const auto &image = request.image;
        const auto levels = static_cast<unsigned>(std::bit_width(std::max(image.width, image.height)));
        auto resource = create_texture_2d(device.native(), image.width, image.height, format, D3D12_RESOURCE_FLAG_NONE,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr, request.name, levels);
        textures.push_back({std::move(resource), format, levels});
        staged.push_back(stage_mips(device.native(), textures.back(), request));
    }

    auto &list = device.begin();
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto &texture = textures[i];
        for (unsigned mip = 0; mip < texture.mip_levels; ++mip) {
            D3D12_TEXTURE_COPY_LOCATION source{.pResource = staged[i].buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
            source.PlacedFootprint = staged[i].layouts[mip];
            D3D12_TEXTURE_COPY_LOCATION destination{.pResource = texture.resource.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            destination.SubresourceIndex = mip;
            list.CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        }
        Device::transition(list, *texture.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, SampledTexture::read_state);
    }
    device.submit();
    return textures;
}

} // namespace tajs::graphics
