#include "engine/graphics/memory/texture_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>
#include <utility>

namespace tajs::graphics {
namespace {
struct Mapping {
    ID3D12Heap* heap = nullptr;
    UINT        first = 0, tiles = 0;
    void apply(CommandQueue& queue, ID3D12Resource& resource) const {
        if (!heap)
            return;
        D3D12_TILED_RESOURCE_COORDINATE origin{0, 0, 0, first};
        D3D12_TILE_REGION_SIZE          region{tiles, FALSE, 0, 0, 0};
        UINT                            offset = 0;
        queue.retain_mapping_target(resource).UpdateTileMappings(&resource, 1, &origin, &region, heap, 1, nullptr, &offset, &tiles,
                                                                 D3D12_TILE_MAPPING_FLAG_NONE);
    }
};

// A stable virtual address for a growing suffix. Map the entire packed tail
// together and expose only initialized levels through MostDetailedMip.
SampledTexture sparse_suffix(Device& device, SampledTextureUpload const& upload, SampledTexture const& tail, Mapping& mapping,
                             bool& capacity_deferred) {
    auto const levels = static_cast<unsigned>(upload.mips.size()) + tail.mip_levels;
    if (device.capabilities().tiled_resources < D3D12_TILED_RESOURCES_TIER_2 || upload.virtual_levels < levels ||
        upload.virtual_levels > max_texture_mip_levels || std::max(upload.virtual_width, upload.virtual_height) < 512U ||
        !device.optional_resources_enabled())
        return {};
    auto const first = upload.virtual_levels - levels;
    if (std::max(1U, upload.virtual_width >> first) != upload.mips.front().width ||
        std::max(1U, upload.virtual_height >> first) != upload.mips.front().height)
        return {};
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    if (tail.mapped_tiles) {
        resource = tail.resource;
    } else {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{};
        support.Format = upload.format;
        if (FAILED(device.check_feature_support(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
            !(support.Support2 & D3D12_FORMAT_SUPPORT2_TILED))
            return {};
        auto desc = tail.resource->GetDesc();
        desc.Alignment = 0;
        desc.Width = upload.virtual_width;
        desc.Height = upload.virtual_height;
        desc.MipLevels = static_cast<UINT16>(upload.virtual_levels);
        desc.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
        Microsoft::WRL::ComPtr<ID3D12Device10> enhanced;
        check(device.native().QueryInterface(IID_PPV_ARGS(&enhanced)), "Query reserved texture device");
        auto hr =
            enhanced->CreateReservedResource2(&desc, D3D12_BARRIER_LAYOUT_COMMON, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&resource));
        if (hr == E_OUTOFMEMORY || hr == DXGI_ERROR_UNSUPPORTED)
            return {};
        check(hr, "Reserve material texture");
        if (upload.name)
            resource->SetName(upload.name);
    }
    UINT                     total = 0, count = 1;
    D3D12_PACKED_MIP_INFO    packed{};
    D3D12_SUBRESOURCE_TILING start{};
    device.native().GetResourceTiling(resource.Get(), &total, &packed, nullptr, &count, first, &start);
    auto const tile = first >= packed.NumStandardMips ? packed.StartTileIndexInOverallResource : start.StartTileIndexInOverallResource;
    if (tile >= total || total - tile < tail.mapped_tiles)
        return {};
    auto const added = total - tile - tail.mapped_tiles;
    if (added) {
        auto* heap = extend_texture_tiles(device, *resource.Get(), tail.mapped_tiles, added, upload.subsystem, capacity_deferred);
        if (!heap)
            return {};
        mapping = {heap, std::min<UINT>(first, packed.NumStandardMips), added};
    }
    return {std::move(resource), upload.format, levels, first, total - tile};
}

struct StagedTexture {
    Mapping                                                                mapping;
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

void SampledTexture::write_srv(ID3D12Device& device, D3D12_CPU_DESCRIPTOR_HANDLE const destination, UINT mapping) const {
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{
        .Format = srv_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = mapping,
        .Texture2D = {.MostDetailedMip = first_mip, .MipLevels = mip_levels, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.CreateShaderResourceView(resource.Get(), &view, destination);
}

namespace {
std::vector<SampledTexture> upload_textures(Device& device, std::span<SampledTextureUpload const> const requests,
                                            SampledTexture const* tail, SampledTexture const* partial = nullptr, unsigned x = 0,
                                            unsigned y = 0, bool finished = true, SampledTextureUpload const* strip = nullptr,
                                            bool* capacity_deferred = nullptr) {
    if (capacity_deferred)
        *capacity_deferred = false;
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
        auto&                                  layout = staged.emplace_back();
        SampledTexture                         result;
        if (tail) {
            if (!tail->resource || !tail->mip_levels || tail->srv_format != format ||
                tail->mip_levels > static_cast<unsigned>(std::bit_width(std::max(base.width, base.height))) - levels) {
                throw std::invalid_argument("Invalid resident mip suffix.");
            }
            auto next = tail->resource->GetDesc();
            if (next.Format != format || next.MipLevels != tail->mip_levels + tail->first_mip ||
                std::max(UINT64{1}, next.Width >> tail->first_mip) != std::max(1U, base.width >> levels) ||
                std::max(1U, next.Height >> tail->first_mip) != std::max(1U, base.height >> levels)) {
                throw std::invalid_argument("Resident mip suffix does not follow the supplied prefix.");
            }
            bool mapping_deferred = false;
            if (partial)
                result = *partial;
            else
                result = sparse_suffix(device, request, *tail, layout.mapping, mapping_deferred);
            if (!result.resource) {
                next.Alignment = 0;
                next.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
                next.Width = base.width;
                next.Height = base.height;
                next.MipLevels = static_cast<UINT16>(levels + tail->mip_levels);
                AdmissionResult outcome{};
                resource = create_optional_resource(device, next, D3D12_RESOURCE_STATE_COMMON, request.name, request.subsystem, nullptr,
                                                    nullptr, nullptr, false, &outcome);
                if (!resource) {
                    if (capacity_deferred)
                        *capacity_deferred = mapping_deferred || outcome == AdmissionResult::Deferred;
                    return {};
                }
                result = {std::move(resource), format, next.MipLevels};
            }
        } else {
            resource = create_texture_2d(device.native(), base.width, base.height, format, D3D12_RESOURCE_FLAG_NONE,
                                         D3D12_RESOURCE_STATE_COMMON, nullptr, request.name, request.subsystem, levels);
            result = {std::move(resource), format, levels};
        }
        auto const desc = result.resource->GetDesc();

        std::array<UINT, max_texture_mip_levels>   rows{};
        std::array<UINT64, max_texture_mip_levels> row_bytes{};
        UINT64                                     bytes = 0U;
        auto                                       footprint = desc;
        if (strip) {
            footprint.Width = strip->mips.front().width;
            footprint.Height = strip->mips.front().height;
            footprint.MipLevels = 1;
            footprint.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            footprint.Alignment = 0;
        }
        device.native().GetCopyableFootprints(&footprint, strip ? 0 : result.first_mip, levels, 0U, layout.layouts.data(), rows.data(),
                                              row_bytes.data(), &bytes);
        if (total_bytes > UINT64_MAX - placement_mask) {
            throw std::length_error("The sampled texture batch exceeds the upload address range.");
        }
        auto const offset = (total_bytes + placement_mask) & ~placement_mask;
        if (bytes == UINT64_MAX || bytes > UINT64_MAX - offset) {
            throw std::length_error("The sampled texture batch exceeds the upload address range.");
        }
        for (unsigned mip = 0U; mip < levels; ++mip) {
            auto const& source = strip ? *strip : request;
            if (source.mips[mip].row_count != rows[mip] || source.mips[mip].row_bytes != row_bytes[mip]) {
                throw std::invalid_argument("Sampled texture upload rows do not match the device texture layout.");
            }
            layout.layouts[mip].Offset += offset;
        }
        total_bytes = offset + bytes;
        textures.push_back(std::move(result));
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
        auto const                                          bytes = boundary(end) - base;
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> targets;
        for (auto i = first; i < end; ++i) {
            targets.push_back(textures[i].resource);
            for (std::size_t mip = 0; mip < requests[i].mips.size(); ++mip)
                staged[i].layouts[mip].Offset -= base;
        }
        auto fill = [&](ID3D12Resource& arena) {
            constexpr D3D12_RANGE no_read{};
            void*                 mapped = nullptr;
            check(arena.Map(0, &no_read, &mapped), "Map texture upload arena");
            for (auto i = first; i < end; ++i)
                pack_rows(static_cast<std::uint8_t*>(mapped), staged[i], strip ? *strip : requests[i]);
            D3D12_RANGE const written{0, bytes};
            arena.Unmap(0, &written);
        };
        bool const growing = tail && tail->resource.Get() == targets.front().Get();
        auto       record = [&](CommandQueue& queue, ID3D12GraphicsCommandList& list, ID3D12Resource& arena) {
            // Order remapping after previous graphics readers. The copy
            // engine only writes finer mips outside the published view.
            if ((growing || partial) && &queue != &device.mapping_queue())
                check(queue.native().Wait(&device.submission_fence(), device.last_submission()), "Wait for texture readers");
            for (auto i = first; i < end; ++i) {
                auto const& texture = textures[i];
                staged[i].mapping.apply(queue, *texture.resource.Get());
                for (unsigned mip = 0; mip < requests[i].mips.size(); ++mip) {
                    D3D12_TEXTURE_COPY_LOCATION const source{
                        .pResource = &arena, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = staged[i].layouts[mip]};
                    D3D12_TEXTURE_COPY_LOCATION const destination{.pResource = texture.resource.Get(),
                                                                  .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                                                  .SubresourceIndex = texture.first_mip + mip};
                    list.CopyTextureRegion(&destination, x, y, 0, &source, nullptr);
                }
            }
        };
        bool const copied = (tail || bytes >= 65536U) && device.copy_queue().try_copy(device, fill, targets, bytes, record);
        keep_alive.clear();
        if (tail)
            keep_alive.push_back(tail->resource.Get());
        for (auto const& target : targets)
            keep_alive.push_back(target.Get());
        Microsoft::WRL::ComPtr<ID3D12Resource> staging;
        if (!copied) {
            staging = device.stage_upload(bytes);
            fill(*staging.Get());
            keep_alive.push_back(staging.Get());
        }
        device.retain_upload_targets(keep_alive);
        auto& list = device.begin();
        if (!copied)
            record(device.mapping_queue(), list, *staging.Get());
        for (auto i = first; i < end; ++i) {
            auto const& texture = textures[i];
            auto const  prefix = static_cast<unsigned>(requests[i].mips.size());
            if (!finished)
                continue;
            if (tail && !growing) {
                for (unsigned mip = 0; mip < tail->mip_levels; ++mip) {
                    Device::transition(list, *tail->resource.Get(), SampledTexture::read_state, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                       tail->first_mip + mip);
                    D3D12_TEXTURE_COPY_LOCATION const source{.pResource = tail->resource.Get(),
                                                             .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                                             .SubresourceIndex = tail->first_mip + mip};
                    D3D12_TEXTURE_COPY_LOCATION const destination{.pResource = texture.resource.Get(),
                                                                  .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                                                  .SubresourceIndex = texture.first_mip + prefix + mip};
                    list.CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
                    Device::transition(list, *tail->resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, SampledTexture::read_state,
                                       tail->first_mip + mip);
                }
            }
            if (texture.mapped_tiles) {
                for (unsigned mip = 0; mip < (growing ? prefix : texture.mip_levels); ++mip)
                    Device::transition(list, *texture.resource.Get(), D3D12_RESOURCE_STATE_COMMON, SampledTexture::read_state,
                                       texture.first_mip + mip);
            } else
                Device::transition(list, *texture.resource.Get(), D3D12_RESOURCE_STATE_COMMON, SampledTexture::read_state);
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

SampledTexture promote_sampled_texture(Device& device, SampledTextureUpload const& prefix, SampledTexture const& resident,
                                       bool* capacity_deferred) {
    auto result = upload_textures(device, std::span(&prefix, 1U), &resident, nullptr, 0, 0, true, nullptr, capacity_deferred);
    if (result.empty()) {
        return {};
    }
    return std::move(result.front());
}

bool upload_mip_strip(Device& device, SampledTextureUpload const& prefix, SampledTexture const& resident, SampledTexture& partial,
                      std::size_t& offset, std::uint64_t allowance, bool* capacity_deferred) {
    validate_upload(prefix);
    if (prefix.mips.size() != 1 || offset >= prefix.bytes.size() || bool(offset) != bool(partial.resource.Get()))
        throw std::invalid_argument("Invalid material strip cursor.");
    auto     level = prefix.mips.front();
    unsigned block = 1, stride = 4;
    switch (prefix.format) {
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
            block = 4;
            stride = 8;
            break;
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            block = 4;
            stride = 16;
            break;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            break;
        default:
            throw std::invalid_argument("Unsupported material strip format.");
    }
    if (offset % stride || allowance < stride || level.width % block || level.height % block ||
        level.row_bytes != level.width / block * stride || level.row_count != level.height / block)
        throw std::invalid_argument("Invalid material strip footprint.");
    auto const column = static_cast<unsigned>(offset % level.row_bytes);
    auto const row = static_cast<unsigned>(offset / level.row_bytes);
    if (column || allowance < level.row_bytes) {
        level.row_count = 1;
        level.row_bytes = static_cast<unsigned>(std::min<std::uint64_t>(level.row_bytes - column, allowance / stride * stride));
    } else {
        level.row_count = static_cast<unsigned>(std::min<std::uint64_t>(level.row_count - row, allowance / level.row_bytes));
    }
    level.width = level.row_bytes / stride * block;
    level.height = level.row_count * block;
    auto strip = prefix;
    strip.mips = std::span(&level, 1U);
    strip.bytes = prefix.bytes.subspan(offset, static_cast<std::size_t>(level.row_count) * level.row_bytes);
    auto result = upload_textures(device, std::span(&prefix, 1U), &resident, offset ? &partial : nullptr, column / stride * block,
                                  row * block, offset + strip.bytes.size() == prefix.bytes.size(), &strip, capacity_deferred);
    if (result.empty())
        return false;
    partial = std::move(result.front());
    offset += strip.bytes.size();
    return true;
}
} // namespace tajs::graphics
