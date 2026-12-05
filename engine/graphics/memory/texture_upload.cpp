#include "engine/graphics/memory/texture_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/block_compression.h"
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
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, D3D12_REQ_MIP_LEVELS> layouts{};
    std::uint64_t end = 0;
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

void stage_mips(ID3D12Resource &upload, const StagedTexture &staged, unsigned levels,
                const SampledTextureUpload &request) {
    std::vector<RgbaImage> mips;
    mips.reserve(levels - 1);
    for (unsigned i = 1; i < levels; ++i) {
        const auto &parent = mips.empty() ? request.image : mips.back();
        mips.push_back(downsample(parent, request.color_space));
    }

    const D3D12_RANGE no_read{0, 0};
    void *mapped = nullptr;
    check(upload.Map(0, &no_read, &mapped), "Map texture upload arena");
    for (unsigned i = 0; i < levels; ++i) {
        const auto &image = i ? mips[i - 1] : request.image;
        const auto &layout = staged.layouts[i];
        auto *target = static_cast<std::uint8_t *>(mapped) + layout.Offset;
        if (request.compression != assets::TextureCompression::None) {
            block_compression::encode(image, request.compression, target, layout.Footprint.RowPitch);
            continue;
        }
        const auto source_pitch = static_cast<std::size_t>(image.width) * rgba_components;
        for (unsigned row = 0; row < image.height; ++row) {
            std::memcpy(target + static_cast<std::size_t>(row) * layout.Footprint.RowPitch,
                        image.pixels.data() + row * source_pitch, source_pitch);
        }
    }
    const D3D12_RANGE written{staged.layouts.front().Offset, staged.end};
    upload.Unmap(0, &written);
}

} // namespace

DXGI_FORMAT sampled_texture_format(const SampledTextureUpload &request) {
    using enum assets::TextureCompression;
    validate(request.image);
    if (request.compression != None && ((request.image.width % 4) || (request.image.height % 4))) {
        throw std::invalid_argument("Block compression requires texture width and height divisible by four.");
    }
    const bool srgb = request.color_space == TextureColorSpace::Srgb;
    switch (request.compression) {
        case None: return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        case BC1: return srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
        case BC3: return srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        case BC5:
            if (srgb) throw std::invalid_argument("BC5 requires linear two-channel data.");
            return DXGI_FORMAT_BC5_UNORM;
        case BC7: return srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
    }
    throw std::invalid_argument("Unknown texture compression format.");
}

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
    std::vector<SampledTexture> textures;
    std::vector<StagedTexture> staged;
    std::vector<ID3D12Resource *> keep_alive;
    textures.reserve(requests.size());
    staged.reserve(requests.size());
    keep_alive.reserve(requests.size() + 1);
    std::uint64_t total_bytes = 0;
    constexpr std::uint64_t placement_mask = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1;
    for (const auto &request : requests) {
        const auto format = sampled_texture_format(request);
        const auto &image = request.image;
        const auto levels = request.generate_mips ? static_cast<unsigned>(std::bit_width(std::max(image.width, image.height))) : 1u;
        auto resource = create_texture_2d(device.native(), image.width, image.height, format, D3D12_RESOURCE_FLAG_NONE,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr, request.name, levels);
        auto &layout = staged.emplace_back();
        const auto desc = resource->GetDesc();
        UINT64 bytes = 0;
        device.native().GetCopyableFootprints(&desc, 0, levels, 0, layout.layouts.data(), nullptr, nullptr, &bytes);
        if (total_bytes > UINT64_MAX - placement_mask) {
            throw std::length_error("The sampled texture batch exceeds the upload address range.");
        }
        const auto offset = (total_bytes + placement_mask) & ~placement_mask;
        if (bytes == UINT64_MAX || bytes > UINT64_MAX - offset) {
            throw std::length_error("The sampled texture batch exceeds the upload address range.");
        }
        for (unsigned mip = 0; mip < levels; ++mip) {
            layout.layouts[mip].Offset += offset;
        }
        total_bytes = layout.end = offset + bytes;
        keep_alive.push_back(resource.Get());
        textures.push_back({std::move(resource), format, levels});
    }

    auto upload = device.stage_upload(total_bytes);
    for (std::size_t i = 0; i < textures.size(); ++i) {
        stage_mips(*upload.Get(), staged[i], textures[i].mip_levels, requests[i]);
    }
    keep_alive.push_back(upload.Get());
    device.retain_upload_targets(keep_alive);
    auto &list = device.begin();
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto &texture = textures[i];
        for (unsigned mip = 0; mip < texture.mip_levels; ++mip) {
            D3D12_TEXTURE_COPY_LOCATION source{.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
            source.PlacedFootprint = staged[i].layouts[mip];
            D3D12_TEXTURE_COPY_LOCATION destination{.pResource = texture.resource.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            destination.SubresourceIndex = mip;
            list.CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        }
        Device::transition(list, *texture.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, SampledTexture::read_state);
    }
    device.submit(false, false);
    return textures;
}

} // namespace tajs::graphics
