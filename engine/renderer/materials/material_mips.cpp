#include "engine/renderer/materials/material_mips.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/assets/derived_data.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/tasks.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/materials/texture_product_upload.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
struct MaterialCharts {
    struct Island {
        scene::Bounds                    bounds;
        std::array<DirectX::XMFLOAT2, 2> low, high;
    };
    std::vector<Island> islands;
    std::size_t         referenced_vertices = 0;
};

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

// A UV seam splits vertex indices. Partition the indexed triangles once
// for both coordinate sets. Hard-normal splits can subdivide a chart too,
// so each piece needs its own projected bounds, not the whole section's.
std::shared_ptr<MaterialCharts const> mesh_charts(assets::MeshAsset const& mesh) {
    auto  result = std::make_shared<MaterialCharts>();
    auto& charts = result->islands;
    // Mark referenced vertices during union. The bounds pass can then read
    // each one once in storage order and skip every unused vertex. Points
    // and lines still contribute a single chart for the section.
    std::vector<unsigned> parent(mesh.vertices.size(), UINT_MAX);
    auto                  root = [&](unsigned i) {
        if (parent[i] == UINT_MAX) {
            parent[i] = i;
        }
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    if (mesh.topology == assets::MeshTopology::Triangles) {
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            auto const first = root(mesh.indices[i]);
            parent[root(mesh.indices[i + 1])] = first;
            parent[root(mesh.indices[i + 2])] = first;
        }
    } else {
        for (auto index : mesh.indices) {
            parent[index] = mesh.indices.front();
        }
    }
    std::vector<unsigned> slots(parent.size(), UINT_MAX);
    auto                  include = [&](unsigned index) {
        auto&            slot = slots[root(index)];
        auto const&      vertex = mesh.vertices[index];
        auto const       position = vertex.position;
        std::array const coordinates{vertex.uv, vertex.uv1};
        if (slot == UINT_MAX) {
            slot = static_cast<unsigned>(charts.size());
            charts.push_back({{position, position}, coordinates, coordinates});
            return;
        }
        auto& chart = charts[slot];
        auto& bounds = chart.bounds;
        bounds.min.x = std::min(bounds.min.x, position.x);
        bounds.min.y = std::min(bounds.min.y, position.y);
        bounds.min.z = std::min(bounds.min.z, position.z);
        bounds.max.x = std::max(bounds.max.x, position.x);
        bounds.max.y = std::max(bounds.max.y, position.y);
        bounds.max.z = std::max(bounds.max.z, position.z);
        for (unsigned set = 0; set < 2; ++set) {
            chart.low[set].x = std::min(chart.low[set].x, coordinates[set].x);
            chart.low[set].y = std::min(chart.low[set].y, coordinates[set].y);
            chart.high[set].x = std::max(chart.high[set].x, coordinates[set].x);
            chart.high[set].y = std::max(chart.high[set].y, coordinates[set].y);
        }
    };
    for (unsigned index = 0; index < mesh.vertices.size(); ++index) {
        if (parent[index] != UINT_MAX) {
            include(index);
            ++result->referenced_vertices;
        }
    }
    return result;
}

unsigned requested_mip(MaterialMipStream const& stream, unsigned requested, double pixels, std::array<double, 2> span,
                       std::array<float, 2> scale) {
    // An earlier placement or chart can already require finer detail.
    for (unsigned mip = requested; mip > 0; --mip) {
        auto const& level = stream.product.mips[mip];
        // Compare longest spans. A narrow page of a uniformly mapped grid
        // shrinks in screen and UV space together along its short axis.
        auto const chart = std::max(level.width * span[0], level.height * span[1]);
        auto const full = std::min(level.width * std::abs(double(scale[0])), level.height * std::abs(double(scale[1])));
        if (std::min(chart, full) >= pixels) {
            return mip;
        }
    }
    return 0;
}

// Placements share each projection across their bindings. Keep the
// reduction local until a whole range is complete. Another placement
// or binding of the same stream can only refine the final request.
struct MipRequest {
    MaterialTextures::Publication::StreamView const* view;
    GpuTextureBinding const*                         binding;
    std::array<float, 2>                             scale;
    unsigned                                         level;
};
using Islands = std::span<MaterialCharts::Island const>;
void project_charts(unsigned width, unsigned height, Islands islands, DirectX::XMMATRIX const& transform, std::span<MipRequest> requests,
                    double single_span) {
    for (auto const& chart : islands) {
        auto const pixels = single_span > 0. ? single_span : projected_span(chart.bounds, transform, width, height);
        if (pixels <= 0.) {
            continue;
        }
        bool needs_detail = false;
        for (auto& request : requests) {
            if (!request.level) {
                continue;
            }
            auto const& binding = *request.binding;
            auto const  set = binding.flags & 1U;
            // Repetition must not reduce the existing detail request.
            auto const u = std::min(1., static_cast<double>(chart.high[set].x) - chart.low[set].x);
            auto const v = std::min(1., static_cast<double>(chart.high[set].y) - chart.low[set].y);
            auto const extent = [&](auto const& row) { return std::abs(row.x) * u + std::abs(row.y) * v; };
            request.level = requested_mip(*request.view->stream, request.level, pixels, {extent(binding.uv_row0), extent(binding.uv_row1)},
                                          request.scale);
            needs_detail |= request.level != 0;
        }
        if (!needs_detail) {
            break;
        }
    }
}
void merge_requests(std::span<MipRequest const> requests) {
    for (auto const& request : requests) {
        auto& desired = request.view->demand->requested;
        desired = std::min(desired, request.level);
    }
}

// Batch the long tails across placements. Bounded scratch and a single
// join per batch avoid issuing and waiting for jobs on every mesh.
class ChartBatch {
public:
    ChartBatch(unsigned width, unsigned height) : width_(width), height_(height) {}

    [[nodiscard]] bool empty() const { return ranges_.empty(); }

    void project(Islands islands, DirectX::XMMATRIX const& transform, std::span<MipRequest> requests, double span) {
        // A nearby mesh often saturates every binding in the first few
        // islands. Handle those and small meshes inline before queuing work.
        auto const prefix = islands.size() <= 256 ? islands.size() : 32U;
        project_charts(width_, height_, islands.first(prefix), transform, requests, islands.size() == 1 ? span : 0.);
        merge_requests(requests);
        if (islands.size() == prefix || std::ranges::none_of(requests, &MipRequest::level)) {
            return;
        }
        islands = islands.subspan(prefix);
        while (!islands.empty()) {
            auto const count = std::min<std::size_t>(2048, islands.size());
            ranges_.push_back({islands.first(count), transform, pending_.size(), requests.size()});
            pending_.insert(pending_.end(), requests.begin(), requests.end());
            islands = islands.subspan(count);
            if (ranges_.size() == 256) {
                finish();
            }
        }
    }

    void finish() {
        if (empty()) {
            return;
        }
        std::atomic_size_t next{};
        auto const         lanes = std::min<std::size_t>(ranges_.size(), 4);
        core::parallel_invoke(static_cast<unsigned>(lanes), [&] {
            for (;;) {
                auto const i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= ranges_.size()) {
                    return;
                }
                auto const& range = ranges_[i];
                project_charts(width_, height_, range.islands, range.transform, std::span(pending_).subspan(range.first, range.count), 0.);
            }
        });
        merge_requests(pending_);
        ranges_.clear();
        pending_.clear();
    }

private:
    struct Range {
        Islands           islands;
        DirectX::XMMATRIX transform;
        std::size_t       first, count;
    };
    unsigned const          width_, height_;
    std::vector<Range>      ranges_;
    std::vector<MipRequest> pending_;
};

void project_mip_demand(MaterialTextures::Publication const& publication, MaterialMipStats& stats, std::span<SceneInstance const> instances,
                        RenderMeshMap const& meshes, scene::Camera const& camera, unsigned width, unsigned height) {
    auto const projection = camera.view() * camera.projection(static_cast<float>(width) / static_cast<float>(height));
    for (auto const& [slot, view] : publication.streams) {
        view.demand->requested = view.stream->mip(*view.stream->coarse);
    }

    ChartBatch              batch(width, height);
    std::vector<MipRequest> requests;
    auto const              same_instance = [](auto const& a, auto const& b) { return a.instance == b.instance; };
    for (auto group : publication.footprints | std::views::chunk_by(same_instance)) {
        auto const& instance = instances[group.front().instance];
        // Source rows retained for shadow and ray queries can overlap
        // the camera pages. Their masks were already pinned at publication.
        if (!instance.readers.camera) {
            continue;
        }
        auto const span = projected_span(instance.bounds, projection, width, height);
        if (span <= 0.) {
            continue;
        }
        requests.clear();
        for (auto const& footprint : group) {
            ++stats.requests;
            auto const& view = publication.streams.at(footprint.slot);
            if (view.demand->requested) {
                requests.push_back({&view, &publication.bindings->records.at(footprint.binding), footprint.scale, view.demand->requested});
            }
        }
        if (requests.empty()) {
            continue;
        }
        auto& cache = meshes.at(instance.mesh.get())->material_charts;
        if (!cache) {
            // Earlier placements may already require the finest levels.
            // Resolve those results before partitioning another mesh.
            if (!batch.empty()) {
                batch.finish();
                for (auto& request : requests) {
                    request.level = request.view->demand->requested;
                }
                if (std::ranges::none_of(requests, &MipRequest::level)) {
                    continue;
                }
            }
            auto const start = std::chrono::steady_clock::now();
            cache = mesh_charts(*instance.mesh);
            stats.chart_build_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            ++stats.chart_builds;
            stats.chart_vertices += cache->referenced_vertices;
        } else {
            ++stats.chart_cache_hits;
        }
        auto const transform = DirectX::XMLoadFloat4x4(&instance.transform) * projection;
        batch.project(cache->islands, transform, requests, span);
    }
    batch.finish();
}

struct MipDemand {
    unsigned requested;
    unsigned peer_admitted;
};

MipDemand merge_demand(MaterialMipStream& stream, MaterialMipReader const& reader) {
    auto const coarse = stream.mip(*stream.coarse);
    MipDemand  merged{coarse, coarse};
    std::erase_if(stream.demands, [&](auto const& link) {
        auto request = link.lock();
        if (request) {
            merged.requested = std::min(merged.requested, request->requested);
            if (request.get() != &reader)
                merged.peer_admitted = std::min(merged.peer_admitted, request->admitted);
        }
        return !request;
    });
    return merged;
}

unsigned scheduled_mip(MaterialMipStream const& stream) {
    if (stream.pending)
        return stream.mip(*stream.pending);
    return stream.mip(*stream.resident) - (stream.partial_bytes != 0);
}

// A paused descriptor may outlive several trips to the coarse level.
// Only a completed suffix can be rediscovered by another funded reader.
void demote_to_coarse(MaterialMipStream& stream) {
    if (stream.resident == stream.coarse) {
        return;
    }
    if (!stream.pending && !stream.partial_bytes) {
        stream.retained = stream.resident;
    }
    stream.resident = stream.coarse;
}

// Upload submissions retain their own targets until completion. Dropping
// an unpublished suffix never changes an existing reader's descriptor.
void abandon_promotion(MaterialMipStream& stream, bool preserve_backing, MaterialMipStats& stats) {
    auto const& resident = stream.resident->texture;
    if ((stream.partial_bytes && stream.partial.resource == resident.resource) ||
        (stream.pending && stream.pending->texture.resource == resident.resource &&
         stream.pending->texture.mapped_tiles > resident.mapped_tiles)) {
        // A peer still funding this sparse suffix needs the cursor for its
        // already mapped prefix. Only the resource can retire those tiles.
        if (preserve_backing) {
            return;
        }
        stream.resident = stream.coarse;
    }
    stream.partial = {};
    stream.partial_bytes = 0;
    stream.pending.reset();
    ++stats.stale;
}

std::uint64_t pending_payload(MaterialMipStream const& stream) {
    if (stream.pending) {
        auto const shared = stream.pending->texture.resource == stream.resident->texture.resource;
        return stream.pending->payload_bytes - (shared ? stream.resident->payload_bytes : 0U);
    }
    if (!stream.partial_bytes)
        return 0;
    auto const resident = stream.mip(*stream.resident);
    auto const shared = stream.partial.resource == stream.resident->texture.resource;
    return stream.product.mips[resident].offset - stream.product.mips[resident - 1].offset + (shared ? 0U : stream.resident->payload_bytes);
}

constexpr std::uint64_t excess(std::uint64_t usage, std::uint64_t limit) { return usage - std::min(usage, limit); }

// Retain immutable level metadata for demand estimates. Only staging bytes are evictable.
// Leave room for another promotion before trimming again. Active transfers are exempt.
void trim_cpu(MaterialTextures::Publication const& publication, MaterialMipStats& stats) {
    if (stats.cpu_chain_bytes > stats.cpu_budget_bytes) {
        std::vector<MaterialMipStream*> idle;
        for (auto const& [slot, view] : publication.streams) {
            auto& stream = *view.stream;
            if (!stream.partial.resource && !stream.product.bytes.empty())
                idle.push_back(&stream);
        }
        std::stable_sort(idle.begin(), idle.end(), [](auto a, auto b) {
            if (a->last_upload != b->last_upload)
                return a->last_upload < b->last_upload;
            return a->product.bytes.size() > b->product.bytes.size();
        });
        auto const target = stats.cpu_budget_bytes - stats.cpu_budget_bytes / 10;
        for (auto* stream : idle) {
            if (stats.cpu_chain_bytes <= target)
                break;
            auto& bytes = stream->product.bytes;
            stats.cpu_chain_bytes -= bytes.size();
            std::vector<std::uint8_t>().swap(bytes);
            ++stats.cpu_evictions;
        }
    }
    stats.cpu_over_budget_bytes = excess(stats.cpu_chain_bytes, stats.cpu_budget_bytes);
}

// Limit background reads to one product at a time per publication. A changed
// camera can abandon a request without waiting for its worker.
bool source_ready(MaterialMipStream& stream, std::shared_ptr<MaterialMipReader> const& reader, bool busy, MaterialMipStats& stats) {
    if (!stream.product.bytes.empty()) {
        stream.last_upload = std::chrono::steady_clock::now();
        return true;
    }
    if (!stream.reload.valid()) {
        if (!busy) {
            std::packaged_task<assets::TextureProduct()> task([source = stream.coarse->source, settings = stream.product.settings] {
                return assets::cached_texture_product(source->bytes(), settings);
            });
            auto                                         future = task.get_future();
            if (core::try_schedule(core::Priority::Background, [work = std::move(task)]() mutable noexcept { work(); })) {
                stream.reload = std::move(future);
                stream.reload_reader = reader;
            }
        }
        return false;
    }
    if (stream.reload.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    auto        loaded = stream.reload.get();
    auto const& levels = stream.product.mips;
    if (!std::equal(levels.begin(), levels.end(), loaded.mips.begin(), loaded.mips.end(), [](auto a, auto b) {
            return a.width == b.width && a.height == b.height && a.offset == b.offset && a.row_bytes == b.row_bytes &&
                   a.row_count == b.row_count;
        }))
        throw std::runtime_error("Reloaded texture does not match the published mip chain.");
    stream.product.bytes = std::move(loaded.bytes);
    stream.last_upload = std::chrono::steady_clock::now();
    ++stats.cpu_reloads;
    return true;
}

// One bounded promotion per view update. Published mip levels stay
// immutable. No shader can observe an uninitialized finer level.
bool promote(graphics::Device& device, MaterialMipStream& stream, unsigned merged, std::uint64_t budget, std::uint64_t remaining,
             MaterialMipStats& stats) {
    auto const& product = stream.product;
    auto const  first = stream.mip(*stream.resident);
    auto const  end = product.mips[first].offset;
    if (first <= merged)
        return false;
    unsigned target = first - 1;
    // A partial destination has a fixed subresource layout. Otherwise
    // batch adjacent levels into one copy submission when both limits fit.
    if (!stream.partial_bytes) {
        auto const room = std::min(budget, remaining - std::min(remaining, stream.resident->payload_bytes));
        while (target > merged && end - product.mips[target - 1].offset <= room)
            --target;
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
    prefix.bytes = prefix.bytes.subspan(offset, end - offset);
    auto const                   previous = stream.partial_bytes;
    graphics::ResidencyShortfall shortfall{};
    if (!previous && prefix.bytes.size() <= budget) {
        stream.partial = graphics::promote_sampled_texture(device, prefix, stream.resident->texture, &shortfall);
        if (!stream.partial.resource) {
            stats.shortfall = std::max(stats.shortfall, shortfall);
            ++stats.gpu_admission_blocked;
            return false;
        }
        stream.partial_bytes = prefix.bytes.size();
    } else if (!graphics::upload_mip_strip(device, prefix, stream.resident->texture, stream.partial, stream.partial_bytes, budget,
                                           &shortfall)) {
        stats.shortfall = std::max(stats.shortfall, shortfall);
        ++stats.gpu_admission_blocked;
        return false;
    }
    stats.uploaded_bytes += stream.partial_bytes - previous;
    if (stream.partial_bytes != prefix.bytes.size())
        return false;
    auto texture = std::exchange(stream.partial, graphics::SampledTexture{});
    stream.partial_bytes = 0;
    stream.submission = device.last_submission();
    stream.pending = std::make_shared<RenderTexture const>(RenderTexture{.source = stream.coarse->source,
                                                                         .key = stream.coarse->key,
                                                                         .texture = std::move(texture),
                                                                         .payload_bytes = product.bytes.size() - offset});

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
    // Every replacement suffix must start at a valid BC resource extent.
    if (product.settings.compression != assets::TextureCompression::None)
        for (unsigned i = 1; i <= level; ++i)
            if (product.mips[i].width % 4 || product.mips[i].height % 4)
                return i - 1;
    return level;
}

std::shared_ptr<MaterialMipReader> MaterialMipStream::attach() {
    auto const level = mip(*coarse);
    auto       request = std::make_shared<MaterialMipReader>(MaterialMipReader{level, level});
    std::erase_if(demands, [](auto const& link) { return link.expired(); });
    demands.push_back(request);
    return request;
}

void MaterialTextures::withdraw_mip_demand() { release_mip_demand(nullptr); }

void MaterialTextures::release_mip_demand(Publication const* replacement) {
    for (auto const& [slot, view] : current_.streams) {
        if (replacement) {
            auto const next = replacement->streams.find(slot);
            if (next != replacement->streams.end() && next->second.demand == view.demand) {
                continue;
            }
        }
        auto&      stream = *view.stream;
        auto const coarse = stream.mip(*stream.coarse);
        // Last-use protection belongs to the actual bound descriptors.
        // Keeping an inactive claim can also retain an unbound promotion
        // observed by another reader, even after that reader leaves.
        *view.demand = {coarse, coarse};
        if (stream.reload.valid() && stream.reload_reader.lock() == view.demand) {
            stream.reload = {};
        }
        auto const funding = merge_demand(stream, *view.demand).peer_admitted;
        if ((stream.pending || stream.partial_bytes) && funding > scheduled_mip(stream)) {
            abandon_promotion(stream, funding < coarse, mip_stats_);
        }
        // Unfunded requests cannot hold unbound backing after the payer
        // leaves. A still-bound suffix can be rediscovered by a funded view.
        if (funding == coarse) {
            demote_to_coarse(stream);
        }
    }
}

bool MaterialTextures::update_mips(std::span<SceneInstance const> instances, RenderMeshMap const& meshes, scene::Camera const& camera,
                                   unsigned width, unsigned height, unsigned budget_kib, unsigned gpu_mib, unsigned cpu_mib,
                                   bool yield_detail) {
    bool changed = false;
    if (current_.streaming != (budget_kib > 0U)) {
        // Changing policy cannot change shader indices. Pin full products
        // synchronously before an independent view, shaded rays or diagnostics.
        auto next = prepare(instances, budget_kib ? cpu_mib : 0U);
        if (current_.binding_buffer != next.binding_buffer && !current_.entries.empty())
            throw std::logic_error("Changing material residency altered a binding index.");
        std::vector<ID3D12Resource*> retired;
        retiring_resources(next, retired);
        device_.defer_release(retired);
        publish(std::move(next));
        changed = true;
    }
    auto& stats = mip_stats_;
    stats.chart_builds = stats.chart_cache_hits = 0;
    stats.chart_vertices = 0;
    stats.chart_build_ms = 0;
    stats.gpu_budget_bytes = budget_kib ? std::uint64_t{gpu_mib} << 20 : 0;
    stats.cpu_budget_bytes = budget_kib ? std::uint64_t{cpu_mib} << 20 : 0;
    auto const blocked = stats.gpu_budget_blocked != 0;
    stats.gpu_budget_blocked = 0;
    stats.gpu_admission_blocked = 0;
    stats.shortfall = {};
    stats.requested_bytes = stats.pinned_bytes;
    stats.cpu_over_budget_bytes = 0;
    // Another view can have changed shared backing since our last prepare.
    // Use the current peak to determine which existing levels this reader can fund.
    auto usage = stats.pinned_bytes;
    for (auto const& [slot, view] : current_.streams) {
        auto const& stream = *view.stream;
        usage += stream.coarse->payload_bytes + pending_payload(stream);
        if (stream.resident != stream.coarse)
            usage += stream.resident->payload_bytes;
    }
    stats.gpu_over_budget_bytes = budget_kib ? excess(usage, stats.gpu_budget_bytes) : 0;
    auto const low = stats.gpu_budget_bytes - stats.gpu_budget_bytes / 10;
    gpu_trimming_ = stats.gpu_over_budget_bytes || (gpu_trimming_ && usage > low && usage > stats.pinned_bytes);
    if (current_.streams.empty())
        return changed;

    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.MaterialMips", diagnostics::Category::Render);
    stats.requests = stats.shared = stats.pending = stats.deferred = 0;
    stats.mapped_tiles = 0;
    stats.pending_bytes = 0;
    stats.requested_mip = stats.merged_mip = stats.resident_mip = std::numeric_limits<unsigned>::max();
    stats.coarser_than_requested = 0;
    project_mip_demand(current_, stats, instances, meshes, camera, width, height);
    auto const budget = device_.video_memory_budget();
    auto const pressure = budget ? mip_pressure(budget->budget_bytes, budget->usage_bytes, stats.memory_pressure) : MipPressure::Normal;
    stats.memory_pressure = pressure != MipPressure::Normal;
    for (auto const& [slot, view] : current_.streams) {
        auto& stream = *view.stream;
        // A newly funded reader can reuse an initialized suffix held by a
        // paused view, even when there is no room for a second allocation.
        // Only restore it within this reader's payload budget, before
        // admitting a transfer or changing any descriptors.
        if (!yield_detail && !gpu_trimming_ && pressure != MipPressure::Release && stream.resident == stream.coarse && !stream.pending &&
            !stream.partial_bytes && view.demand->requested < stream.mip(*stream.coarse)) {
            if (auto held = stream.retained.lock(); held && held->payload_bytes <= stats.gpu_budget_bytes - usage) {
                usage += held->payload_bytes;
                stream.resident = std::move(held);
                stream.retained.reset();
            }
        }
        view.demand->admitted =
            yield_detail || gpu_trimming_ ? stream.mip(*stream.coarse) : std::max(view.demand->requested, scheduled_mip(stream));
    }

    auto  candidate = current_.streams.end();
    auto& streams = current_.streams;
    stats.pressure_reduced = 0;
    // Prefer a small projected footprint across all sharing views. Retire
    // at most one promoted chain per update while the device is short.
    MaterialMipStream* release = nullptr;
    if (!yield_detail && (pressure == MipPressure::Release || gpu_trimming_ || blocked)) {
        unsigned smallest = UINT_MAX;
        for (auto const& [slot, view] : streams) {
            auto& stream = *view.stream;
            if (stream.pending || stream.partial_bytes || stream.resident == stream.coarse)
                continue;
            auto const [merged, peer_admitted] = merge_demand(stream, *view.demand);
            if (pressure != MipPressure::Release) {
                // A local trim can reclaim unfunded detail. Only device pressure
                // can take a needed level away from another admitted reader.
                if (gpu_trimming_ ? peer_admitted < stream.mip(*stream.coarse) : merged <= stream.mip(*stream.resident))
                    continue;
            }
            auto const& level = stream.product.mips[merged];
            auto const  edge = std::max(level.width, level.height);
            if (edge < smallest) {
                smallest = edge;
                release = &stream;
            }
        }
    }

    if (release)
        ++stats.gpu_evictions;
    else if (gpu_trimming_ && !stats.gpu_over_budget_bytes)
        gpu_trimming_ = false;
    bool     busy = false;
    unsigned desired = 0;
    for (auto it = streams.begin(); it != streams.end(); ++it) {
        auto const& [slot, view] = *it;
        auto& stream = *view.stream;
        auto const [merged, peer_admitted] = merge_demand(stream, *view.demand);
        auto const coarse = stream.mip(*stream.coarse);
        auto const peer_funds_detail = peer_admitted < coarse;
        auto const yielding_exclusive_detail = yield_detail && !peer_funds_detail;
        if (stream.reload.valid()) {
            auto const owns_reload = stream.reload_reader.lock() == view.demand;
            if (((yield_detail || gpu_trimming_) && owns_reload) ||
                (!yield_detail && (merged >= stream.mip(*stream.resident) || stats.memory_pressure)))
                stream.reload = {};
            else if (!yield_detail && !gpu_trimming_ && view.demand->requested < stream.mip(*stream.resident))
                busy = true;
        }
        // Any reader can observe completion first. A view that closed or
        // yielded since scheduling no longer funds the incoming level.
        auto const unfunded = std::min(view.demand->admitted, peer_admitted) > scheduled_mip(stream);
        // A peer can still use the old SRV on a sparse resource whose finer
        // transfer was abandoned. Its attached tiles drain with that resource.
        auto const preserve_peer_backing = yield_detail && peer_funds_detail;
        auto const cancel_partial = unfunded || (!yield_detail && (merged >= stream.mip(*stream.resident) || stats.memory_pressure));
        if (stream.partial_bytes && cancel_partial) {
            abandon_promotion(stream, preserve_peer_backing, stats);
        }
        auto const& levels = stream.product.mips;
        stats.requested_bytes += stream.coarse->payload_bytes + levels[coarse].offset - levels[view.demand->requested].offset;
        stats.shared += stream.demands.size() > 1U;
        stats.requested_mip = std::min(stats.requested_mip, view.demand->requested);
        stats.merged_mip = std::min(stats.merged_mip, merged);
        if (stream.pending && device_.submission_complete(stream.submission)) {
            if (stream.mip(*stream.pending) < merged || unfunded) {
                abandon_promotion(stream, preserve_peer_backing, stats);
            } else {
                stream.resident = std::move(stream.pending);
            }
        }
        if (&stream == release || merged == coarse || yielding_exclusive_detail)
            demote_to_coarse(stream);
        auto& current = current_.entries[slot];
        if (current != stream.resident) {
            ID3D12Resource* retired[] = {current->texture.resource.Get()};
            device_.defer_release(retired);
            write_descriptor(slot, stream.resident.get());
            if (current != stream.coarse)
                stats.resident_bytes -= current->payload_bytes;
            if (stream.resident != stream.coarse)
                stats.resident_bytes += stream.resident->payload_bytes;
            stats.gpu_evictions += yield_detail && stream.mip(*current) < stream.mip(*stream.resident);
            current = stream.resident;
            changed = true;
        }
        stats.mapped_tiles += current->texture.mapped_tiles;
        auto const resident = stream.mip(*current);
        stats.resident_mip = std::min(stats.resident_mip, resident);
        stats.coarser_than_requested += resident > view.demand->requested;
        stats.pressure_reduced += yield_detail ? view.demand->requested < resident : stats.memory_pressure && merged < resident;
        if (stream.pending || stream.partial_bytes) {
            ++stats.pending;
            stats.pending_bytes += pending_payload(stream);
        }
    }
    // Reserve the entire next suffix before starting a strip. This also covers
    // replacements which cannot grow in place. Finish one transfer before
    // opening another so oversize images cannot pin many CPU chains at once.
    auto const used = stats.resident_bytes + stats.pending_bytes;
    auto const remaining = stats.gpu_budget_bytes - std::min(stats.gpu_budget_bytes, used);
    bool       active = false;
    for (auto it = streams.begin(); it != streams.end(); ++it) {
        auto const& [slot, view] = *it;
        auto& stream = *view.stream;
        // A finer request elsewhere may be unfunded. This reader can pay
        // for its own next level without taking on another view's request.
        auto const requested = view.demand->requested;
        auto const resident = stream.mip(*stream.resident);
        if (stream.pending || requested >= resident)
            continue;
        ++stats.deferred;
        if (yield_detail)
            continue;
        auto const& levels = stream.product.mips;
        auto const  cost = levels[resident].offset - levels[resident - 1].offset + stream.resident->payload_bytes;
        if (!stream.partial_bytes && cost > remaining) {
            ++stats.gpu_budget_blocked;
            auto const reader = stream.reload_reader.lock();
            if (!reader || reader == view.demand)
                stream.reload = {};
            continue;
        }
        if (stream.reload.valid() && stream.reload.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            continue;
        if (busy && !stream.reload.valid() && stream.product.bytes.empty())
            continue;
        if (!active && (stream.partial_bytes || stream.reload.valid() || candidate == streams.end() ||
                        (candidate->first < next_slot_ && slot >= next_slot_))) {
            candidate = it;
            desired = requested;
            active = stream.partial_bytes || stream.reload.valid();
        }
    }
    if (!stats.memory_pressure && !gpu_trimming_ && candidate != streams.end()) {
        auto& view = candidate->second;
        auto& stream = *view.stream;
        next_slot_ = candidate->first + 1U;
        if (source_ready(stream, view.demand, busy, stats)) {
            auto const was_partial = stream.partial_bytes != 0;
            auto const completed = promote(device_, stream, desired, static_cast<std::uint64_t>(budget_kib) * 1024U, remaining, stats);
            if (!was_partial && (completed || stream.partial_bytes)) {
                ++stats.pending;
                stats.pending_bytes += pending_payload(stream);
            }
            if (completed || stream.partial_bytes)
                view.demand->admitted = std::max(view.demand->requested, scheduled_mip(stream));
            if (completed)
                --stats.deferred;
        }
    }
    stats.gpu_over_budget_bytes = excess(stats.resident_bytes + stats.pending_bytes, stats.gpu_budget_bytes);
    // A promotion can admit another level and restore an evicted CPU chain.
    stats.admitted_mip = std::numeric_limits<unsigned>::max();
    stats.cpu_chain_bytes = 0;
    for (auto const& [slot, view] : streams) {
        stats.admitted_mip = std::min(stats.admitted_mip, view.demand->admitted);
        stats.cpu_chain_bytes += view.stream->product.bytes.size();
    }
    trim_cpu(current_, stats);
    return changed;
}
} // namespace tajs::renderer
