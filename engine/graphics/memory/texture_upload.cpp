#include "engine/graphics/memory/texture_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>
#include <utility>

namespace tajs::graphics {
namespace {
struct StagedTexture {
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, max_texture_mip_levels> layouts{};
};

void validate_upload(SampledTextureUpload const& upload) {
    if (upload.mips.empty() || upload.mips.size() > max_texture_mip_levels) {
        throw std::invalid_argument("Invalid mip count in a sampled texture upload.");
    }
    auto width = upload.mips.front().width;
    auto height = upload.mips.front().height;
    if (width == 0U || height == 0U || width > max_texture_2d_extent || height > max_texture_2d_extent ||
        upload.mips.size() > static_cast<std::size_t>(std::bit_width(std::max(width, height)))) {
        throw std::invalid_argument("Invalid extent or mip count in a sampled texture upload.");
    }
    std::size_t end = 0U;
    for (auto const& mip : upload.mips) {
        auto const bytes = static_cast<std::size_t>(mip.row_bytes) * mip.row_count;
        if (mip.width != width || mip.height != height || mip.row_bytes == 0U || mip.row_count == 0U || mip.offset != end ||
            bytes > upload.bytes.size() - end) {
            throw std::invalid_argument("Invalid mip layout in a sampled texture upload.");
        }
        end += bytes;
        width = std::max(1U, width / 2U);
        height = std::max(1U, height / 2U);
    }
    if (end != upload.bytes.size()) {
        throw std::invalid_argument("Unexpected data after the sampled texture mip chain.");
    }
}

void pack_rows(std::uint8_t* target, StagedTexture const& staged, SampledTextureUpload const& upload) {
    for (std::size_t i = 0U; i < upload.mips.size(); ++i) {
        auto const& mip = upload.mips[i];
        auto const& layout = staged.layouts[i];
        auto*       destination = target + layout.Offset;
        auto*       source = upload.bytes.data() + mip.offset;
        for (unsigned row = 0U; row < mip.row_count; ++row) {
            auto const* source_row = source + static_cast<std::size_t>(row) * mip.row_bytes;
            auto* const target_row = destination + static_cast<std::size_t>(row) * layout.Footprint.RowPitch;
            static_cast<void>(std::ranges::copy(std::span(source_row, mip.row_bytes), target_row));
        }
    }
}
} // namespace

void SampledTexture::write_srv(ID3D12Device& device, D3D12_CPU_DESCRIPTOR_HANDLE const destination) const {
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{
        .Format = srv_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = mip_levels, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.CreateShaderResourceView(resource.Get(), &view, destination);
}

namespace {
std::vector<SampledTexture> upload_textures(Device& device, std::span<SampledTextureUpload const> const requests,
                                            SampledTexture const* tail) {
    if (requests.empty()) {
        return {};
    }
    std::vector<SampledTexture>  textures;
    std::vector<StagedTexture>   staged;
    std::vector<ID3D12Resource*> keep_alive;
    textures.reserve(requests.size());
    staged.reserve(requests.size());
    keep_alive.reserve(requests.size() + 2U);
    std::uint64_t           total_bytes = 0U;
    constexpr std::uint64_t placement_alignment{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT};
    constexpr auto          placement_mask = placement_alignment - 1U;
    static_assert(std::has_single_bit(placement_alignment));
    for (auto const& request : requests) {
        validate_upload(request);
        auto const                             format = request.format;
        auto const&                            base = request.mips.front();
        auto const                             levels = static_cast<unsigned>(request.mips.size());
        Microsoft::WRL::ComPtr<ID3D12Resource> resource;
        if (tail) {
            if (!tail->resource || !tail->mip_levels || tail->srv_format != format ||
                tail->mip_levels > static_cast<unsigned>(std::bit_width(std::max(base.width, base.height))) - levels) {
                throw std::invalid_argument("Invalid resident mip suffix.");
            }
            auto next = tail->resource->GetDesc();
            if (next.Format != format || next.MipLevels != tail->mip_levels || next.Width != std::max(1U, base.width >> levels) ||
                next.Height != std::max(1U, base.height >> levels)) {
                throw std::invalid_argument("Resident mip suffix does not follow the supplied prefix.");
            }
            // The smaller allocation may have qualified for 4 KiB alignment.
            // Recompute placement for the entire promoted chain.
            next.Alignment = 0;
            next.Width = base.width;
            next.Height = base.height;
            next.MipLevels = static_cast<UINT16>(levels + tail->mip_levels);
            resource = create_optional_resource(device, next, D3D12_RESOURCE_STATE_COPY_DEST, request.name, request.subsystem);
            if (!resource) {
                return {};
            }
        } else {
            resource = create_texture_2d(device.native(), base.width, base.height, format, D3D12_RESOURCE_FLAG_NONE,
                                         D3D12_RESOURCE_STATE_COPY_DEST, nullptr, request.name, request.subsystem, levels);
        }
        auto&                                      layout = staged.emplace_back();
        auto const                                 desc = resource->GetDesc();
        std::array<UINT, max_texture_mip_levels>   rows{};
        std::array<UINT64, max_texture_mip_levels> row_bytes{};
        UINT64                                     bytes = 0U;
        device.native().GetCopyableFootprints(&desc, 0U, levels, 0U, layout.layouts.data(), rows.data(), row_bytes.data(), &bytes);
        if (total_bytes > UINT64_MAX - placement_mask) {
            throw std::length_error("The sampled texture batch exceeds the upload address range.");
        }
        auto const offset = (total_bytes + placement_mask) & ~placement_mask;
        if (bytes == UINT64_MAX || bytes > UINT64_MAX - offset) {
            throw std::length_error("The sampled texture batch exceeds the upload address range.");
        }
        for (unsigned mip = 0U; mip < levels; ++mip) {
            if (request.mips[mip].row_count != rows[mip] || request.mips[mip].row_bytes != row_bytes[mip]) {
                throw std::invalid_argument("Sampled texture upload rows do not match the device texture layout.");
            }
            layout.layouts[mip].Offset += offset;
        }
        total_bytes = offset + bytes;
        textures.push_back({.resource = std::move(resource), .srv_format = format, .mip_levels = desc.MipLevels});
    }

    // Keep complete mip chains together. Rebase the device footprints on
    // aligned texture boundaries, retaining only this submission's resources.
    constexpr std::uint64_t max_batch = 128U * 1024U * 1024U;
    auto                    staging_target = max_batch;
    // Every queue slot can still hold staging. Leave half of the remaining
    // headroom for frame targets and scene publication. A larger individual
    // texture still submits alone with all its authored mips.
    if (total_bytes > max_batch) {
        if (auto budget = device.video_memory_budget(); budget && budget->budget_bytes) {
            auto const free = budget->budget_bytes - std::min(budget->usage_bytes, budget->budget_bytes);
            staging_target = std::clamp<std::uint64_t>(free / (2U * CommandQueue::slot_count), 16U * 1024U * 1024U, max_batch);
        }
    }
    for (std::size_t first = 0; first < textures.size();) {
        auto const base = staged[first].layouts[0].Offset;
        auto const boundary = [&](std::size_t end) { return end == textures.size() ? total_bytes : staged[end].layouts[0].Offset; };
        auto       end = first + 1;
        while (end < textures.size() && boundary(end + 1) - base <= staging_target)
            ++end;
        auto const bytes = boundary(end) - base;
        auto const upload = device.stage_upload(bytes);
        keep_alive.clear();
        if (tail)
            keep_alive.push_back(tail->resource.Get());
        constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
        void*                 mapped = nullptr;
        check(upload->Map(0U, &no_read, &mapped), "Map texture upload arena");
        for (auto i = first; i < end; ++i) {
            keep_alive.push_back(textures[i].resource.Get());
            for (std::size_t mip = 0; mip < requests[i].mips.size(); ++mip)
                staged[i].layouts[mip].Offset -= base;
            pack_rows(static_cast<std::uint8_t*>(mapped), staged[i], requests[i]);
        }
        D3D12_RANGE const written{.Begin = 0U, .End = bytes};
        upload->Unmap(0U, &written);

        keep_alive.push_back(upload.Get());
        device.retain_upload_targets(keep_alive);
        auto& list = device.begin();
        for (auto i = first; i < end; ++i) {
            auto const& texture = textures[i];
            auto const  prefix = static_cast<unsigned>(requests[i].mips.size());
            for (unsigned mip = 0U; mip < prefix; ++mip) {
                D3D12_TEXTURE_COPY_LOCATION const source{
                    .pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = staged[i].layouts[mip]};
                D3D12_TEXTURE_COPY_LOCATION const destination{
                    .pResource = texture.resource.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = mip};
                list.CopyTextureRegion(&destination, 0U, 0U, 0U, &source, nullptr);
            }
            if (tail) {
                Device::transition(list, *tail->resource.Get(), SampledTexture::read_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
                for (unsigned mip = 0; mip < tail->mip_levels; ++mip) {
                    D3D12_TEXTURE_COPY_LOCATION const source{
                        .pResource = tail->resource.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = mip};
                    D3D12_TEXTURE_COPY_LOCATION const destination{.pResource = texture.resource.Get(),
                                                                  .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                                                  .SubresourceIndex = prefix + mip};
                    list.CopyTextureRegion(&destination, 0U, 0U, 0U, &source, nullptr);
                }
                Device::transition(list, *tail->resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, SampledTexture::read_state);
            }
            Device::transition(list, *texture.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, SampledTexture::read_state);
        }
        device.submit(false);
        first = end;
    }
    return textures;
}
} // namespace

std::vector<SampledTexture> upload_sampled_textures(Device& device, std::span<SampledTextureUpload const> requests) {
    return upload_textures(device, requests, nullptr);
}

SampledTexture promote_sampled_texture(Device& device, SampledTextureUpload const& prefix, SampledTexture const& resident) {
    auto result = upload_textures(device, std::span(&prefix, 1U), &resident);
    if (result.empty()) {
        return {};
    }
    return std::move(result.front());
}

} // namespace tajs::graphics
