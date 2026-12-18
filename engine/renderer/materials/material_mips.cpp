#include "engine/renderer/materials/material_mips.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/assets/derived_data.h"
#include "engine/core/tasks.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/materials/texture_product_upload.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
namespace {
// Pause promotion before transient replacement exhausts local memory.
// Separate release and resume thresholds prevent immediate re-promotion.
enum class MipPressure { Normal, Hold, Release };
constexpr MipPressure mip_pressure(std::uint64_t budget, std::uint64_t usage, bool holding) {
    if (!budget)
        return MipPressure::Normal;
    auto const reserve = std::min<std::uint64_t>(64ULL << 20, budget / 100);
    auto const remaining = budget - std::min(budget, usage);
    if (remaining <= reserve)
        return MipPressure::Release;
    return holding && remaining <= 2 * reserve ? MipPressure::Hold : MipPressure::Normal;
}
static_assert(mip_pressure(0, 100, true) == MipPressure::Normal);
static_assert(mip_pressure(1000, 1001, false) == MipPressure::Release);
static_assert(mip_pressure(1000, 985, true) == MipPressure::Hold);
static_assert(mip_pressure(1000, 985, false) == MipPressure::Normal);
static_assert(mip_pressure(1000, 970, true) == MipPressure::Normal);

// Conservative raster estimate, not pixel feedback. Keep the *unclipped*
// projected span for intersecting receivers so a crop at the edge does not
// select a blurrier level. The shared texture key stores just the finest
// request across all visible instances and views.
double projected_span(scene::Bounds const& bounds, DirectX::XMMATRIX const& transform, unsigned width, unsigned height) {
    using namespace DirectX;
    double   left = std::numeric_limits<double>::infinity(), bottom = left, right = -left, top = -left;
    unsigned outside = 63U;
    bool     crosses_near = false;
    for (unsigned corner = 0; corner < 8; ++corner) {
        auto const point = XMVectorSet((corner & 1U) ? bounds.max.x : bounds.min.x, (corner & 2U) ? bounds.max.y : bounds.min.y,
                                       (corner & 4U) ? bounds.max.z : bounds.min.z, 1.F);
        XMFLOAT4   clip{};
        XMStoreFloat4(&clip, XMVector4Transform(point, transform));
        outside &= (clip.x < -clip.w ? 1U : 0U) | (clip.x > clip.w ? 2U : 0U) | (clip.y < -clip.w ? 4U : 0U) | (clip.y > clip.w ? 8U : 0U) |
                   (clip.z < 0.F ? 16U : 0U) | (clip.z > clip.w ? 32U : 0U);
        if (!(clip.w > 0.F && clip.z >= 0.F)) {
            crosses_near = true;
            continue;
        }
        double const x = static_cast<double>(clip.x) / clip.w, y = static_cast<double>(clip.y) / clip.w;
        left = std::min(left, x);
        right = std::max(right, x);
        bottom = std::min(bottom, y);
        top = std::max(top, y);
    }
    if (outside)
        return 0.;
    if (crosses_near)
        return std::numeric_limits<double>::infinity();
    return .5 * std::max((right - left) * width, (top - bottom) * height);
}

unsigned requested_mip(MaterialMipStream const& stream, double pixels, assets::TextureTransform const& uv) {
    auto const coarse = stream.mip(*stream.coarse);
    for (unsigned mip = coarse; mip > 0; --mip) {
        auto const& level = stream.product.mips[mip];
        if (std::min(level.width * std::abs(static_cast<double>(uv.scale[0])), level.height * std::abs(static_cast<double>(uv.scale[1]))) >=
            pixels) {
            return mip;
        }
    }
    return 0;
}

unsigned merge_demand(MaterialMipStream& stream) {
    auto merged = stream.mip(*stream.coarse);
    std::erase_if(stream.demands, [&](auto const& link) {
        auto request = link.lock();
        if (request)
            merged = std::min(merged, *request);
        return !request;
    });
    return merged;
}

// One bounded promotion per view update. Published mip levels stay
// immutable. No shader can observe an uninitialized finer level.
bool promote(graphics::Device& device, MaterialMipStream& stream, unsigned merged, std::uint64_t budget, MaterialMipStats& stats) {
    auto const& product = stream.product;
    auto const  first = stream.mip(*stream.resident);
    auto const  end = product.mips[first].offset;
    unsigned    target = first;
    while (target > merged && end - product.mips[target - 1U].offset <= budget)
        --target;
    if (target == first)
        return false;
    // Keep the decoded top level separate from the retained suffix. Never
    // block the render thread on a cache read, decode or a saturated queue.
    platform::RgbaImage decoded;
    if (stream.omitted_bytes && target == 0) {
        if (first > 1) {
            target = 1;
        } else {
            if (!stream.decoding.valid()) {
                std::packaged_task<platform::RgbaImage()> task(
                    [source = stream.coarse->source] { return assets::decoded_texture(source->bytes()); });
                auto future = task.get_future();
                if (core::try_schedule(core::Priority::Background, [work = std::move(task)]() mutable noexcept { work(); }))
                    stream.decoding = std::move(future);
                return false;
            }
            if (stream.decoding.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return false;
            decoded = stream.decoding.get();
            if (decoded.pixels.size() != stream.omitted_bytes || decoded.width != product.mips.front().width ||
                decoded.height != product.mips.front().height)
                throw std::runtime_error("Decoded material mip does not match the published texture.");
        }
    }
    auto const                    offset = product.mips[target].offset;
    std::vector<core::TextureMip> levels(product.mips.begin() + target, product.mips.begin() + first);
    for (auto& level : levels)
        level.offset -= offset;
    auto prefix = texture_product_upload(product, L"Promoted material mip range");
    prefix.virtual_width = product.mips.front().width;
    prefix.virtual_height = product.mips.front().height;
    prefix.virtual_levels = static_cast<unsigned>(product.mips.size());
    prefix.mips = levels;
    if (!decoded.pixels.empty())
        prefix.bytes = decoded.pixels;
    else
        prefix.bytes = prefix.bytes.subspan(offset - stream.omitted_bytes, end - offset);
    auto texture = graphics::promote_sampled_texture(device, prefix, stream.resident->texture);
    if (!texture.resource)
        return false;
    stream.submission = device.last_submission();
    stream.pending =
        std::make_shared<RenderTexture const>(RenderTexture{.source = stream.coarse->source,
                                                            .key = stream.coarse->key,
                                                            .texture = std::move(texture),
                                                            .payload_bytes = product.bytes.size() + stream.omitted_bytes - offset});
    stats.uploaded_bytes += prefix.bytes.size();
    if (stream.pending->texture.resource.Get() != stream.resident->texture.resource.Get())
        stats.copied_bytes += stream.resident->payload_bytes;
    else
        stats.reused_bytes += stream.resident->payload_bytes;
    return true;
}
} // namespace

unsigned coarse_material_mip(assets::TextureProduct const& product) {
    unsigned level = 0;
    while (level + 1U < product.mips.size() && std::max(product.mips[level].width, product.mips[level].height) > coarse_material_extent)
        ++level;
    return level;
}

std::shared_ptr<unsigned> MaterialMipStream::attach() {
    auto request = std::make_shared<unsigned>(mip(*coarse));
    std::erase_if(demands, [](auto const& link) { return link.expired(); });
    demands.push_back(request);
    return request;
}

bool MaterialTextures::update_mips(std::span<SceneInstance const> instances, scene::Camera const& camera, unsigned width, unsigned height,
                                   unsigned budget_kib) {
    bool changed = false;
    if (current_.streaming != (budget_kib > 0U)) {
        // Changing policy cannot change shader indices. Pin full products
        // synchronously before an independent, ray or diagnostic view.
        auto next = prepare(instances, budget_kib > 0U);
        if (current_.binding_buffer != next.binding_buffer && !current_.entries.empty())
            throw std::logic_error("Changing material residency altered a binding index.");
        std::vector<ID3D12Resource*> retired;
        retiring_resources(next, retired);
        device_.defer_release(retired);
        publish(std::move(next));
        changed = true;
    }
    if (current_.streams.empty())
        return changed;

    auto const pending_bytes = [](MaterialMipStream const& stream) {
        auto const shared = stream.pending->texture.resource.Get() == stream.resident->texture.resource.Get();
        return stream.pending->payload_bytes - (shared ? stream.resident->payload_bytes : 0U);
    };
    auto& stats = mip_stats_;
    stats.requests = stats.shared = stats.pending = stats.deferred = 0;
    stats.mapped_tiles = stats.budget_blocked = 0;
    stats.pending_bytes = 0;
    stats.requested_mip = stats.merged_mip = stats.resident_mip = std::numeric_limits<unsigned>::max();
    auto const projection = camera.view() * camera.projection(static_cast<float>(width) / static_cast<float>(height));
    for (auto const& [slot, view] : current_.streams)
        *view.demand = view.stream->mip(*view.stream->coarse);
    unsigned last_instance = UINT_MAX;
    double   span = 0.;
    for (auto const& footprint : current_.footprints) {
        if (last_instance != footprint.instance) {
            last_instance = footprint.instance;
            span = projected_span(instances[last_instance].bounds, projection, width, height);
        }
        auto const& view = current_.streams.at(footprint.slot);
        if (span > 0.) {
            ++stats.requests;
            auto const mip = requested_mip(*view.stream, span, footprint.transform);
            *view.demand = std::min(*view.demand, mip);
        }
    }

    auto       candidate = current_.streams.end();
    auto&      streams = current_.streams;
    auto const budget = device_.video_memory_budget();
    auto const pressure = budget ? mip_pressure(budget->budget_bytes, budget->usage_bytes, stats.memory_pressure) : MipPressure::Normal;
    stats.memory_pressure = pressure != MipPressure::Normal;
    stats.pressure_reduced = 0;
    // Prefer a small projected footprint across all sharing views. Retire
    // at most one promoted chain per update while the device is short.
    MaterialMipStream* release = nullptr;
    if (pressure == MipPressure::Release) {
        unsigned smallest = UINT_MAX;
        for (auto const& [slot, view] : streams) {
            auto& stream = *view.stream;
            if (stream.pending || stream.resident == stream.coarse)
                continue;
            auto const  mip = merge_demand(stream);
            auto const& level = stream.product.mips[mip];
            auto const  edge = std::max(level.width, level.height);
            if (edge < smallest) {
                smallest = edge;
                release = &stream;
            }
        }
    }
    MaterialMipStream* decoding = nullptr;
    unsigned           desired = 0;
    for (auto it = streams.begin(); it != streams.end(); ++it) {
        auto const& [slot, view] = *it;
        auto&      stream = *view.stream;
        auto const merged = merge_demand(stream);
        if (stream.decoding.valid()) {
            if (merged != 0 || stats.memory_pressure || stream.omitted_bytes > std::uint64_t{budget_kib} * 1024U)
                stream.decoding = {};
            else
                decoding = &stream;
        }
        stats.shared += stream.demands.size() > 1U;
        stats.requested_mip = std::min(stats.requested_mip, *view.demand);
        stats.merged_mip = std::min(stats.merged_mip, merged);
        if (stream.pending && device_.submission_complete(stream.submission)) {
            if (stream.mip(*stream.pending) < merged) {
                ++stats.stale;
                // In-place growth attached new heaps to the resident resource.
                // The old SRV cannot release those tiles or extend that mapping
                // again. Retire it through the normal descriptor swap below.
                if (stream.pending->texture.resource == stream.resident->texture.resource &&
                    stream.pending->texture.mapped_tiles > stream.resident->texture.mapped_tiles)
                    stream.resident = stream.coarse;
                stream.pending.reset();
            } else {
                stream.resident = std::move(stream.pending);
            }
        }
        if (&stream == release || merged == stream.mip(*stream.coarse))
            stream.resident = stream.coarse;
        auto& current = current_.entries[slot];
        if (current != stream.resident) {
            ID3D12Resource* retired[] = {current->texture.resource.Get()};
            device_.defer_release(retired);
            write_descriptor(slot, stream.resident.get());
            if (current != stream.coarse)
                stats.resident_bytes -= current->payload_bytes;
            if (stream.resident != stream.coarse)
                stats.resident_bytes += stream.resident->payload_bytes;
            current = stream.resident;
            changed = true;
        }
        stats.mapped_tiles += current->texture.mapped_tiles;
        auto const resident = stream.mip(*current);
        stats.resident_mip = std::min(stats.resident_mip, resident);
        stats.pressure_reduced += stats.memory_pressure && merged < resident;
        if (stream.pending) {
            ++stats.pending;
            stats.pending_bytes += pending_bytes(stream);
        } else if (merged < resident && *view.demand == merged) {
            // Round robin among eligible textures. A low-budget or hidden
            // view cannot consume transfer budget for a different view.
            ++stats.deferred;
            auto const& levels = stream.product.mips;
            if (levels[resident].offset - levels[resident - 1U].offset > std::uint64_t{budget_kib} * 1024U) {
                ++stats.budget_blocked;
                continue;
            }
            if (candidate == streams.end() || (candidate->first < next_slot_ && slot >= next_slot_)) {
                candidate = it;
                desired = merged;
            }
        }
    }
    if (!stats.memory_pressure && candidate != streams.end()) {
        auto& stream = *candidate->second.stream;
        next_slot_ = candidate->first + 1U;
        if (decoding && decoding != &stream && stream.omitted_bytes && !desired && stream.mip(*stream.resident) == 1)
            return changed;
        if (promote(device_, stream, desired, static_cast<std::uint64_t>(budget_kib) * 1024U, stats)) {
            ++stats.pending;
            --stats.deferred;
            stats.pending_bytes += pending_bytes(stream);
        }
    }
    return changed;
}
} // namespace tajs::renderer
