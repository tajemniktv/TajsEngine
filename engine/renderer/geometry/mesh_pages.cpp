#include "engine/renderer/geometry/mesh_pages.h"
#include "engine/assets/virtual_geometry_product.h"

#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/virtual_geometry.h"
#include "engine/renderer/geometry/vertex_stream.h"
#include "engine/renderer/visibility/clip_bounds.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/scene/document.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"

#include "engine/core/tasks.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_set>

namespace tajs::renderer {
void MeshPageDraw::apply_to(scene::EvaluatedStaticMeshSection& row) const {
    if (!resource || !generation || generation != resource->page_generation || resource->source != mesh)
        throw std::logic_error("Stale mesh page binding.");
    row.mesh = mesh;
    row.mesh_clusters = clusters;
    row.static_mesh_lod = partial ? 1U : level;
    row.page_residency = pinned ? scene::PageResidency::Pinned : scene::PageResidency::Detail;
    row.source_triangles = source_triangles;
    row.bounds = scene::mesh_bounds(*mesh, DirectX::XMLoadFloat4x4(&row.transform));
}

struct MeshPageCook {
    std::shared_future<std::shared_ptr<assets::MeshPageHierarchy const>> result;
};

// Current readers own the immutable CPU product and GPU draws. The directory
// keeps only weak references so it cannot retain obsolete geometry or work.
struct MeshPageDirectory {
    std::weak_ptr<assets::MeshAsset const>         source;
    std::weak_ptr<assets::MeshPageHierarchy const> hierarchy;
    std::weak_ptr<MeshPageCook>                    cook;
    struct Key {
        std::size_t  group;
        std::uint8_t level;
        bool         gpu, clustered, partial;
        auto operator<=>(Key const&) const = default;
    };
    std::map<Key, std::weak_ptr<MeshPageDraw const>> draws;
    std::shared_ptr<MeshPageDraw const> find(Key key, float scale) const {
        auto const it = draws.find(key);
        if (it == draws.end())
            return {};
        auto draw = it->second.lock();
        if (!draw || (key.partial && scale != draw->projection_scale))
            return {};
        if (!draw->resource || !draw->generation || draw->resource->page_generation != draw->generation)
            throw std::logic_error("Invalid resident page generation.");
        return draw;
    }
};

struct PendingMeshPage {
    std::shared_ptr<MeshPageDraw>          draw;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    std::size_t                            source;
    std::size_t                            group;
};

namespace {
using namespace DirectX;

// Pinned pages share one allocation per source. Independently evictable
// refinements own individual VB + IB allocations. The backing guard
// accounts for D3D allocation granularity independently of the payload cap.
// CPU page selection and dense instance selection have separate limits.
constexpr std::size_t cpu_row_limit = 4096;
constexpr auto        backing_limit = mesh_page_backing_limit;
constexpr auto        page_group = graphics::MemorySubsystem::MeshPages;

bool fits_cpu_rows(std::size_t used, std::size_t pages, std::size_t instances) {
    return used <= cpu_row_limit && instances && pages <= (cpu_row_limit - used) / instances;
}

std::size_t draw_bytes(MeshPageDraw const& draw) {
    return assets::mesh_geometry_bytes(*draw.mesh) + (draw.clusters ? draw.clusters->clusters.size() * sizeof(assets::MeshCluster) : 0U) +
           (draw.source_triangles ? draw.source_triangles->size() * sizeof(unsigned) : 0U);
}

assets::MeshPageHierarchy hierarchy_pages(std::shared_ptr<assets::MeshAsset const> const& source,
                                          assets::DerivedDataOptions const&               options) {
    return assets::partition_virtual_geometry(source, assets::virtual_geometry_product(source, options),
                                              source->indices.size() / (3U * page_min_triangles));
}

std::shared_ptr<MeshPageDraw> cook_page(assets::MeshPageHierarchy const& hierarchy, std::size_t group, std::uint8_t level, bool clustered,
                                        float scale, bool partial = false) {
    auto draw = std::make_shared<MeshPageDraw>();
    draw->level = level;
    draw->pinned = level == hierarchy.pages[group].fallback_level();
    draw->mesh = assets::compact_mesh_page(hierarchy, group, level);
    std::vector<unsigned> order;
    auto const&           groups = hierarchy.pages[group].groups;
    if (!groups.empty()) {
        auto const&           local = hierarchy.pages[group];
        assets::ClusteredMesh commands;
        if (level) {
            // The pinned reduction is exactly the page root. Its children are absent.
            commands.mesh = draw->mesh;
            auto const& root = groups.back();
            commands.clusters.push_back({root.min, root.max, 0, root.index_count});
        } else {
            auto const&                b = hierarchy.pages[group].bounds;
            auto const                 faces = std::span(hierarchy.source_triangles).subspan(b.first_index / 3, b.index_count / 3);
            assets::VirtualGeometry    page{draw->mesh, groups, {faces.begin(), faces.end()}};
            std::vector<unsigned char> available;
            if (partial) {
                // Keep one exact branch and the complete sibling set at every
                // split along its path. Every other subtree terminates at the
                // sibling root. Physical compaction remaps both indices and IDs.
                available.resize(groups.size());
                std::vector<bool> split(groups.size());
                for (unsigned node = groups.front().parent; node != ~0U; node = groups.at(node).parent)
                    split[node] = true;
                for (unsigned i = 0; i < groups.size(); ++i)
                    available[i] = groups[i].parent == ~0U || split.at(groups[i].parent);
            }
            auto selection = resident_geometry(page, scale, 1.F, available);
            commands = std::move(selection.draws);
            if (partial) {
                if (local.ancestor_indices || selection.cooked_groups.size() == groups.size())
                    return {};
                draw->partial = true;
                draw->mesh = commands.mesh;
            }
            selection.source_triangles.resize(draw->mesh->indices.size() / 3, ~0U);
            if (!std::ranges::is_partitioned(selection.source_triangles, [](unsigned face) { return face != ~0U; }))
                throw std::logic_error("Page source faces must precede simplified faces.");
            draw->source_triangles = std::make_shared<std::vector<unsigned> const>(std::move(selection.source_triangles));
        }
        commands.page_parent = local.parent;
        if (local.ancestor_indices) {
            commands.forest_pages = static_cast<unsigned>(hierarchy.pages.size());
            commands.ancestor_count = static_cast<unsigned>(hierarchy.ancestors.size());
            auto const base = static_cast<unsigned>(commands.clusters.size());
            auto const first = static_cast<unsigned>(draw->mesh->indices.size() - local.ancestor_indices);
            for (auto const& a : hierarchy.ancestors) {
                auto const parent = a.parent == ~0U ? ~0U : base + a.parent;
                commands.clusters.push_back({a.min, a.max, first + a.first_index, a.index_count, 0, parent, a.error_m * scale});
            }
        }
        draw->clusters = std::make_shared<assets::ClusteredMesh const>(std::move(commands));
        return draw;
    }
    if (clustered && assets::static_mesh_candidate(*draw->mesh)) {
        draw->clusters = std::make_shared<assets::ClusteredMesh const>(assets::build_mesh_clusters(draw->mesh, level ? nullptr : &order));
        draw->mesh = draw->clusters->mesh;
    }
    if (!level) {
        auto const& bounds = hierarchy.pages[group].bounds;
        auto const  faces = std::span(hierarchy.source_triangles).subspan(bounds.first_index / 3, bounds.index_count / 3);
        auto        ids = std::make_shared<std::vector<unsigned>>();
        ids->reserve(faces.size());
        for (std::size_t i = 0; i < faces.size(); ++i) {
            ids->push_back(faces[order.empty() ? i : order[i]]);
        }
        draw->source_triangles = std::move(ids);
    }
    return draw;
}

void upload_pages(RenderResources& resources, std::span<PendingMeshPage const> pending, MeshLodSelection& result) {
    std::vector<graphics::StaticBufferUpload> uploads;
    uploads.reserve(pending.size());
    std::vector<std::span<std::byte const>> streams;
    streams.reserve(2 * pending.size());
    auto&       stats = result.status.paging;
    std::size_t offset = 0;
    for (std::size_t i = 0; i < pending.size();) {
        auto*      buffer = pending[i].buffer.Get();
        auto const first = streams.size();
        do {
            auto const& page = pending[i++];
            auto const& mesh = *page.draw->mesh;
            auto const  vertices = std::as_bytes(std::span(mesh.vertices));
            auto const  indices = std::as_bytes(std::span(mesh.indices));
            streams.push_back(vertices);
            streams.push_back(indices);
            auto const bytes = vertices.size() + indices.size();
            result.uploads.push_back({page.source, page.group, page.draw->level, offset, bytes});
            offset += bytes;
        } while (i < pending.size() && pending[i].buffer.Get() == buffer);
        uploads.push_back({.bytes = streams[first],
                           .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER |
                                          D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                           .name = L"Indexed mesh page",
                           .subsystem = page_group,
                           .destination = buffer,
                           .additional = std::span(streams).subspan(first + 1)});
    }
    auto const  buffers = graphics::upload_static_buffers(resources.device(), uploads);
    std::size_t i = 0;
    for (auto const& buffer : buffers) {
        UINT base = 0;
        do {
            auto&      draw = *pending[i++].draw;
            auto const vertex_bytes = static_cast<UINT>(draw.mesh->vertices.size() * sizeof(assets::MeshVertex));
            auto const index_bytes = static_cast<UINT>(draw.mesh->indices.size() * sizeof(unsigned));
            draw.resource = resources.remember_mesh(draw.mesh, buffer, buffer);
            draw.resource->vertex_view.BufferLocation += base;
            draw.resource->vertex_view.SizeInBytes = vertex_bytes;
            draw.resource->previous_vertex_view = draw.resource->vertex_view;
            draw.resource->index_view.BufferLocation += base + vertex_bytes;
            draw.resource->index_view.SizeInBytes = index_bytes;
            base += vertex_bytes + index_bytes;
        } while (i < pending.size() && pending[i].buffer.Get() == buffer.Get());
    }
    stats.uploads += pending.size();
    stats.staging_bytes += offset;
}

} // namespace

struct RetiredMeshPage {
    std::weak_ptr<RenderMesh>              owner;
    std::weak_ptr<assets::MeshAsset const> source;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    std::size_t                            bytes;
    std::optional<std::uint64_t>           retired_after{};
};

void MeshPageCache::retire_unused(RenderResources& resources) {
    auto& spare_ = resources.retired_page_;
    // Once the last draw owner is gone, no later submission can use
    // this allocation. Include any open recording before fixing the fence.
    if (!spare_ || spare_->retired_after || !spare_->owner.expired() || resources.device().is_recording())
        return;
    spare_->retired_after = resources.device().last_submission();
}

// Poll only bounded tickets, never the scene. Publish one complete batch per
// selection to avoid rebuilding a large viewport once per finished mesh.
bool MeshPageCache::cooks_ready() const {
    return batch_.empty() ? retry_queue_ : std::ranges::all_of(batch_, [](auto const& weak) {
        auto ticket = weak.lock();
        return !ticket || ticket->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
}

void MeshPageCache::publish(Entry& entry, RenderResources& resources, bool clusters, MeshLodSelection& result, std::size_t& alive,
                            std::size_t& growth_remaining, std::size_t& feedback_remaining, std::vector<PendingMeshPage>& uploads,
                            bool yield_detail) {
    auto&       stats = result.status.paging;
    auto&       device = resources.device();
    auto const& hierarchy = *entry.hierarchy;
    auto&       spare_ = resources.retired_page_;
    auto const& directory = entry.directory;
    auto        key = [&](std::size_t group, std::uint8_t level, bool partial) {
        return MeshPageDirectory::Key{group, level, entry.gpu_geometry, clusters, partial};
    };
    auto const count = hierarchy.pages.size();
    auto const fail = [&](MeshPageFallback reason) {
        stats.fallback = std::max(stats.fallback, reason);
        if (reason == MeshPageFallback::Admission) {
            result.retry_admission = true;
            ++stats.device_denied;
        }
        if (reason == MeshPageFallback::BackingLimit)
            ++stats.backing_denied;
        if (reason == MeshPageFallback::RowLimit) {
            ++stats.row_denied;
            stats.feedback_overflow |= entry.gpu_geometry;
        }
    };
    auto const original = [&] {
        entry.published.reset();
        entry.staged_partial.clear();
        entry.pinned.clear();
        for (std::size_t i = 0; i < count; ++i) {
            entry.resident[i] = hierarchy.pages[i].fallback_level();
        }
    };
    if (!count || entry.route == Entry::Route::Recovered) {
        original();
        return;
    }
    auto const feedback_after =
        entry.gpu_geometry ? PageFeedback::remaining_after_source(feedback_remaining, count, entry.instances) : feedback_remaining;
    // Keep the reservation used to fund this cut. A previous hardware
    // refusal must not admit an unfunded replacement partway through.
    if (!feedback_after || entry.route == Entry::Route::RowLimit) {
        fail(MeshPageFallback::RowLimit);
        original();
        return;
    }
    bool const reuse = entry.published && entry.clusters == clusters;
    bool const reproject = entry.gpu_geometry && entry.published_scale != entry.projection_scale;
    // All pinned ranges share admission, lifetime and fence retirement.
    // Charge their combined allocation exactly once, on the first range.
    std::size_t pinned_bytes = 0;
    for (auto const& page : hierarchy.pages) {
        auto const bytes = page.bytes(page.fallback_level());
        if (bytes > backing_limit - pinned_bytes) {
            fail(MeshPageFallback::BackingLimit);
            original();
            return;
        }
        pinned_bytes += bytes;
    }
    std::uint64_t                remaining = growth_remaining;
    std::vector<PendingMeshPage> pending;
    std::size_t                  committed = 0, added = 0;
    auto const                   admit = [&](std::size_t group, std::uint8_t level,
                                             std::shared_ptr<MeshPageDraw const> current) -> std::shared_ptr<MeshPageDraw const> {
        bool const pinned_range = level == hierarchy.pages[group].fallback_level();
        bool const partial = !pinned_range && entry.mixed(group);
        if (!current && !pinned_range) {
            current = directory->find(key(group, level, partial), entry.projection_scale);
            if (current) {
                ++stats.live_reuses;
                ++stats.cook_hits;
                if (spare_ && spare_->buffer == current->resource->vertices)
                    spare_.reset();
            }
        }
        // Retain the focused reader's compatible page, including a shared
        // generation with view-specific thresholds. Keep every pinned range.
        if (yield_detail && !pinned_range && (!current || !resources.focused_pages_.contains(current->generation))) {
            fail(MeshPageFallback::ResidencyPriority);
            result.retry_admission = true;
            return {};
        }
        if (pinned_range && group && !current) {
            auto page = cook_page(hierarchy, group, level, clusters, entry.projection_scale);
            pending.push_back({page, pending.front().buffer, entry.source_order, group});
            return page;
        }
        auto const physical_bytes = partial ? entry.partial_cost[group] : hierarchy.pages[group].bytes(level);
        auto const desc = graphics::buffer_description(pinned_range ? pinned_bytes : physical_bytes, D3D12_RESOURCE_FLAG_NONE);
        auto const bytes = current ? current->committed_bytes : device.native().GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
        if (bytes > backing_limit - stats.committed_bytes - committed) {
            fail(MeshPageFallback::BackingLimit);
            return {};
        }
        if (current) {
            committed += bytes;
            if (entry.gpu_geometry && current->projection_scale != entry.projection_scale && current->clusters &&
                (!level || current->clusters->ancestor_count)) {
                // In-flight draws keep the old thresholds. Only the command
                // metadata depends on the lens, transform and pixel target.
                auto        draw = std::make_shared<MeshPageDraw>(*current);
                auto        metadata = std::make_shared<assets::ClusteredMesh>(*current->clusters);
                auto const& groups = hierarchy.pages.at(group).groups;
                for (std::size_t i = 0; i < metadata->clusters.size(); ++i) {
                    auto& cluster = metadata->clusters[i];
                    if (cluster.refine_below_w > 0.F) {
                        auto const  first = metadata->clusters.size() - metadata->ancestor_count;
                        auto const& g = i < first ? groups.at(i) : hierarchy.ancestors.at(i - first);
                        cluster.refine_below_w = g.error_m * entry.projection_scale;
                    }
                }
                draw->clusters = std::move(metadata);
                draw->projection_scale = entry.projection_scale;
                if (!draw->backing)
                    draw->backing = current;
                return draw;
            }
            return current;
        }
        std::shared_ptr<MeshPageDraw> page;
        if (partial)
            page = std::make_shared<MeshPageDraw>(*entry.staged_partial[group]);
        bool const cacheable = entry.gpu_geometry && !pinned_range && !level && !partial;
        if (cacheable) {
            auto const match = std::ranges::find_if(recent_, [&](RecentCut const& cut) {
                return cut.group == group && cut.scale == entry.projection_scale && cut.source.lock() == hierarchy.source;
            });
            if (match != recent_.end()) {
                page = std::make_shared<MeshPageDraw>(match->draw);
                std::rotate(recent_.begin(), match, match + 1);
                ++stats.cook_hits;
                // The compact mesh is unique to this immutable cut. A prior
                // publication can still own its combined VB/IB. Rebind it
                // without growing the live backing or extending cache lifetime.
                auto live = resources.find_mesh(*page->mesh);
                if (live && live->page_generation && live->vertices.Get() == live->indices.Get() &&
                    live->vertices->GetDesc().Width == desc.Width) {
                    if (spare_ && spare_->buffer == live->vertices)
                        spare_.reset();
                    page->resource = std::move(live);
                    page->generation = page->resource->page_generation;
                    page->projection_scale = entry.projection_scale;
                    page->directory = directory;
                    directory->draws[key(group, level, partial)] = page;
                    page->committed_bytes = bytes;
                    page->reserved_tiles = graphics::reserved_buffer_tiles(*page->resource->vertices.Get());
                    committed += bytes;
                    ++stats.live_reuses;
                    return page;
                }
            }
        }
        // A retired page can still be referenced by an older publication
        // or a command list. Never wait for it or overwrite a live range.
        bool const recycle = !pinned_range && spare_ && spare_.use_count() == 1 && spare_->owner.expired() &&
                             spare_->source.lock() == hierarchy.source && spare_->buffer->GetDesc().Width == desc.Width &&
                             device.optional_resources_enabled() && !device.is_recording() &&
                             device.submission_complete(spare_->retired_after.value_or(device.last_submission()));
        if (!recycle && alive + added > 2 * backing_limit - bytes) {
            result.retry_admission = true;
            fail(MeshPageFallback::BackingLimit);
            return {};
        }
        graphics::AdmissionResult outcome{};
        auto buffer = recycle ? spare_->buffer
                              : graphics::create_optional_resource(device, desc, D3D12_RESOURCE_STATE_COMMON, L"Indexed mesh page",
                                                                   page_group, nullptr, nullptr, &remaining, entry.gpu_geometry, &outcome);
        if (!buffer) {
            result.shortfall = std::max(result.shortfall, graphics::residency_shortfall(outcome));
            fail(MeshPageFallback::Admission);
            return {};
        }
        if (!page) {
            page = cook_page(hierarchy, group, level, clusters, entry.projection_scale);
            if (cacheable) {
                auto const&           data = *page->clusters;
                auto const            payload = page->mesh->vertices.capacity() * sizeof(assets::MeshVertex) +
                                                page->mesh->indices.capacity() * sizeof(unsigned) +
                                                data.clusters.capacity() * sizeof(assets::MeshCluster) +
                                                (data.position_indices ? data.position_indices->capacity() * sizeof(unsigned) : 0U) +
                                                page->source_triangles->capacity() * sizeof(unsigned);
                constexpr std::size_t limit = 2U * 1024U * 1024U;
                if (payload <= limit) {
                    while (recent_.size() >= 8 || stats.cached_payload_bytes + payload > limit) {
                        stats.cached_payload_bytes -= recent_.back().payload;
                        recent_.pop_back();
                    }
                    recent_.insert(recent_.begin(), {hierarchy.source, group, entry.projection_scale, *page, payload});
                    stats.cached_payload_bytes += payload;
                }
            }
        }
        page->committed_bytes = bytes;
        page->reserved_tiles = graphics::reserved_buffer_tiles(*buffer.Get());
        pending.push_back({page, std::move(buffer), entry.source_order, group});
        committed += bytes;
        if (recycle) {
            spare_.reset();
            ++stats.recycled_buffers;
        } else {
            added += bytes;
        }
        return page;
    };
    // Admission of a source's pinned set is atomic. Retain the original
    // indexed mesh if even one group would otherwise have no valid draw.
    MeshPageSet pinned;
    pinned.reserve(count);
    MeshPageSet shared_roots;
    if (!reuse) {
        for (std::size_t i = 0; i < count; ++i) {
            auto shared = directory->find(key(i, hierarchy.pages[i].fallback_level(), false), entry.projection_scale);
            if (!shared) {
                shared_roots.clear();
                break;
            }
            shared_roots.push_back(std::move(shared));
        }
        stats.live_reuses += shared_roots.size();
    }
    for (std::size_t i = 0; i < count; ++i) {
        auto page = admit(i, hierarchy.pages[i].fallback_level(),
                          reuse                  ? entry.pinned[i]
                          : shared_roots.empty() ? nullptr
                                                 : shared_roots[i]);
        if (!page) {
            original();
            return;
        }
        pinned.push_back(std::move(page));
    }
    auto next = pinned;
    for (std::size_t i = 0; i < count; ++i) {
        auto& level = entry.selected[i];
        if (level != pinned[i]->level) {
            auto const current = reuse && entry.resident[i] == level ? entry.published->at(i) : nullptr;
            bool const same = current && current->partial == entry.mixed(i) && (!current->partial || !reproject);
            auto       page = admit(i, level, same ? current : nullptr);
            if (page) {
                next[i] = std::move(page);
            } else {
                level = pinned[i]->level;
                if (entry.mixed(i))
                    entry.staged_partial[i].reset();
            }
        }
    }
    for (auto& page : pending) {
        page.draw->directory = directory;
        page.draw->projection_scale = entry.projection_scale;
        page.draw->generation = resources.next_page_generation_++;
        uploads.push_back(std::move(page));
    }
    entry.published_scale = entry.projection_scale;
    stats.page_rows += count * entry.instances;
    feedback_remaining = *feedback_after;
    // Account once per source, including permanently pinned pages hidden
    // by resident detail. Do not charge placement multiplicity or spares.
    stats.committed_bytes += committed;
    stats.pinned_bytes += pinned_bytes;
    std::size_t payload = pinned_bytes;
    for (std::size_t i = 0; i < count; ++i)
        if (next[i] != pinned[i])
            payload += assets::mesh_geometry_bytes(*next[i]->mesh);
    if (payload > committed)
        throw std::logic_error("Page payload exceeds admitted backing.");
    stats.allocation_slack_bytes += committed - payload;
    auto const& carrier = hierarchy.pages.front();
    if (carrier.ancestor_indices) {
        auto const indices = carrier.ancestor_indices * sizeof(unsigned);
        stats.ancestor_bytes +=
            indices + sizeof(assets::MeshVertex) * (carrier.fallback_level() ? carrier.pinned_extra_vertices : carrier.fine_extra_vertices);
        if (next.front() != pinned.front())
            stats.ancestor_bytes += indices + sizeof(assets::MeshVertex) * carrier.fine_extra_vertices;
    }
    // Pinned ranges share a single backing owned by their first page.
    stats.reserved_tiles += pinned.front()->reserved_tiles;
    for (std::size_t i = 0; i < count; ++i)
        if (next[i] != pinned[i])
            stats.reserved_tiles += next[i]->reserved_tiles;
    alive += added;
    growth_remaining = remaining;
    if (!reuse || next != *entry.published) {
        if (reuse && entry.gpu_geometry && !spare_ && !pending.empty() && device.optional_resources_enabled()) {
            for (std::size_t i = 0; i < count; ++i) {
                auto const& old = entry.published->at(i);
                if (old == next[i] || old->pinned || old->reserved_tiles || !old->resource || old->committed_bytes > 1024U * 1024U)
                    continue;
                spare_ = std::make_shared<RetiredMeshPage>(old->resource, hierarchy.source, old->resource->vertices, old->committed_bytes);
                break;
            }
        }
        entry.published = std::make_shared<MeshPageSet const>(std::move(next));
        entry.pinned = std::move(pinned);
        entry.clusters = clusters;
    }
}

void MeshPageCache::select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                           FrameOptions const& options, MeshLodSelection& result, RenderResources* resources, float turn_radians,
                           bool interactive, bool yield_detail, PageFeedback const* feedback) {
    bool const deferred = interactive && resources && options.gpu_geometry && uses_mesh_clusters(options);
    if (!deferred || cooks_ready())
        batch_.clear();
    bool const collecting = batch_.empty();
    retry_queue_ = false;
    std::size_t           queued_bytes = 0;
    constexpr std::size_t input_limit = 32U * 1024U * 1024U;
    constexpr std::size_t source_limit = 32;
    if (!options.mesh_page_budget_kib || options.output == Output::PathReference || width == 0 || height == 0) {
        recent_.clear();
        entries_.clear();
        batch_.clear();
        return;
    }
    auto&             status = result.status;
    auto&             stats = status.paging;
    auto const        view = camera.view();
    auto const        forward = XMMatrixTranspose(view).r[2];
    auto const        view_projection = view * camera.projection(static_cast<float>(width) / static_cast<float>(height));
    std::size_t const budget = std::size_t{options.mesh_page_budget_kib} * 1024;
    double const      threshold = status.demand ? status.demand->camera.error_pixels
                                                : (options.static_mesh_lod_error_pixels > 0 ? options.static_mesh_lod_error_pixels : 1.);
    stats.target_error_pixels = threshold;
    auto const focal = options.gpu_geometry ? geometry_focal_pixels(camera, width, height) : 0.F;
    for (auto& pair : entries_) {
        pair.second.seen = false;
    }
    // Preserve first-seen scene order as the tie-breaker, independent of
    // allocation addresses and hash table iteration order.
    std::vector<Entry*>               order;
    scene::EvaluatedStaticMeshSection proxy;
    assets::MeshAsset                 local_box;
    // Resolve each source once during demand evaluation. Only dependent
    // placements need a choice when that source finishes admission.
    std::vector<std::pair<Entry*, std::size_t>> placements;
    for (std::size_t index = 0; index < world.sections.size(); ++index) {
        auto const& section = world.sections[index];
        if (!mesh_lod_candidate(section) || section.mesh->indices.size() < 3U * page_min_triangles) {
            continue;
        }
        // Only the immutable page producer is canonical. Every placement
        // keeps its own authored source for exact queries and inspection.
        auto const page_source = resources ? resources->page_source(section.mesh) : section.mesh;
        auto&      entry = entries_[page_source.get()];
        placements.emplace_back(&entry, index);
        bool const gpu = resources && options.gpu_geometry && uses_mesh_clusters(options);
        if (entry.gpu_geometry != gpu)
            entry = Entry{};
        if (!entry.original) {
            entry.gpu_geometry = gpu;
            entry.original = page_source;
            if (resources) {
                auto& slot = resources->page_directories_[page_source.get()];
                entry.directory = slot.lock();
                if (!entry.directory || entry.directory->source.lock() != page_source) {
                    entry.directory = std::make_shared<MeshPageDirectory>();
                    entry.directory->source = page_source;
                    slot = entry.directory;
                }
            }
        }
        if (!entry.hierarchy && !entry.seen) {
            if (gpu)
                entry.hierarchy = entry.directory->hierarchy.lock();
            if (!entry.hierarchy && deferred && entry.cook && collecting)
                entry.hierarchy = entry.cook->result.get();
            if (!entry.hierarchy && deferred) {
                // A pending entry still owns the source and draws it exactly.
                // Workers never retain the renderer, device or mutable cache.
                entry.seen = true;
                ++stats.pending_sources;
                auto const bytes = assets::mesh_geometry_bytes(*page_source);
                if (collecting && !retry_queue_ && batch_.size() < source_limit &&
                    (batch_.empty() || (queued_bytes < input_limit && bytes <= input_limit - queued_bytes))) {
                    auto ticket = entry.directory->cook.lock();
                    if (!ticket) {
                        ticket = std::make_shared<MeshPageCook>();
                        using Product = std::shared_ptr<assets::MeshPageHierarchy const>;
                        std::packaged_task<Product()> task(
                            [weak = std::weak_ptr(ticket), mesh = std::weak_ptr(page_source), cache = assets::derived_data_options()] {
                                if (auto source = mesh.lock(); source && !weak.expired())
                                    return std::make_shared<assets::MeshPageHierarchy const>(hierarchy_pages(source, cache));
                                return Product{};
                            });
                        ticket->result = task.get_future().share();
                        if (core::try_schedule(core::Priority::Background, [task = std::move(task)]() mutable noexcept { task(); })) {
                            entry.directory->cook = ticket;
                            queued_bytes += bytes;
                        } else {
                            ticket.reset();
                            retry_queue_ = true;
                        }
                    }
                    if (ticket) {
                        batch_.push_back(ticket);
                        entry.cook = std::move(ticket);
                    }
                }
                continue;
            }
            if (!entry.hierarchy)
                entry.hierarchy = std::make_shared<assets::MeshPageHierarchy const>(
                    gpu ? hierarchy_pages(page_source, assets::derived_data_options()) : assets::build_mesh_pages(page_source));
            entry.cook.reset();
            if (gpu)
                entry.directory->hierarchy = entry.hierarchy;
            for (auto const& page : entry.hierarchy->pages) {
                entry.resident.push_back(page.fallback_level());
            }
        }
        if (!entry.hierarchy)
            continue;
        auto const& pages = entry.hierarchy->pages;
        if (!entry.seen) {
            entry.seen = true;
            entry.instances = 0;
            entry.route = Entry::Route::Pages;
            entry.projection_scale = gpu ? std::numeric_limits<float>::epsilon() : 0.F;
            entry.source_order = order.size();
            order.push_back(&entry);
            entry.demand.assign(pages.size(), {});
            entry.selected.resize(pages.size());
        }
        ++entry.instances;
        proxy.transform = section.transform;
        auto const transform = XMLoadFloat4x4(&section.transform);
        if (gpu)
            entry.projection_scale = std::max(entry.projection_scale, focal * geometry_transform_scale(transform) / float(threshold));
        if (feedback && entry.published)
            continue;
        for (std::size_t i = 0; i < pages.size(); ++i) {
            auto const& page = pages[i];
            if (page.reductions.empty()) {
                continue;
            }
            local_box.min = page.bounds.min;
            local_box.max = page.bounds.max;
            auto const current = scene::mesh_bounds(local_box, transform);
            auto const window = turn_bounds(current, camera, turn_radians, turn_radians > 0 ? MeshLodWindow::translation_m : 0.F);
            if (!in_view(window, view_projection))
                continue;
            auto const projection = [&](scene::Bounds const& box, float turn) {
                if (!gpu) {
                    proxy.bounds = box;
                    return mesh_projected_error(proxy, camera, width, height, 1.F, turn);
                }
                // Use the nearest corner just like the GPU cut. Defer the
                // shared placement scale until every instance has contributed.
                auto const nearest =
                    XMVectorSelect(XMLoadFloat3(&box.max), XMLoadFloat3(&box.min), XMVectorGreaterOrEqual(forward, XMVectorZero()));
                float const z = XMVectorGetX(XMVector3Dot(nearest, forward)) + XMVectorGetW(forward);
                return z <= camera.near_distance_m                                      ? std::numeric_limits<double>::infinity()
                       : camera.projection_kind == scene::CameraProjection::Perspective ? 1. / z
                                                                                        : 1.;
            };
            // Both page providers need actual view demand. Speculative turn
            // coverage alone must neither trigger recovery nor report a miss.
            auto&      demand = entry.demand[i];
            auto const scale = projection(window, turn_radians);
            demand.window = std::max(demand.window, scale);
            if (turn_radians <= 0 || in_view(current, view_projection))
                demand.current = std::max(demand.current, turn_radians <= 0 ? scale : projection(current, 0.F));
        }
    }
    std::erase_if(entries_, [](auto const& pair) { return !pair.second.seen; });
    std::erase_if(recent_, [](RecentCut const& cut) { return cut.source.expired(); });
    for (auto const& cut : recent_)
        stats.cached_payload_bytes += cut.payload;

    struct Request {
        Entry*       entry;
        std::size_t  page;
        std::uint8_t desired;
        double       priority;
        bool         current;
        bool         was_partial = false;
    };
    auto const error_pixels = [](assets::MeshPage const& page, std::uint8_t level, double scale) {
        if (!level) {
            return 0.;
        }
        // Even a zero-metric reduction must be exact at a near-plane crossing.
        return std::isfinite(scale) ? scale * page.error(level) : scale;
    };
    auto const misses_current = [&](Request const& request) {
        auto const& entry = *request.entry;
        auto const  level = entry.selected[request.page];
        if (!request.current || level == request.desired)
            return false;
        // A fixed page can miss the finer turn request and still meet
        // the current target at an intermediate level. GPU feedback
        // already describes the required cut.
        auto const& page = entry.hierarchy->pages[request.page];
        return level == page.fallback_level() || error_pixels(page, level, entry.demand[request.page].current) > threshold;
    };
    // Completed records already contain the desired level and projected
    // error. Merge instances of one source by maximum error, then admit in
    // stable source/group order. No CPU visibility or projection on this path.
    if (feedback) {
        for (auto const& request : feedback->requests) {
            auto& demand = order.at(request.source)->demand.at(request.group);
            // Unpublished sources can still contribute CPU requests in
            // pixels. Convert the GPU's target multiples before ranking.
            demand.current = std::max(demand.current, request.priority * threshold);
        }
    }
    std::vector<Request> requests;
    for (auto* entry : order) {
        if (!(feedback && entry->published) && entry->gpu_geometry) {
            for (auto& demand : entry->demand) {
                demand.window *= entry->projection_scale * threshold;
                demand.current *= entry->projection_scale * threshold;
            }
        }
        entry->staged_partial.clear();
        auto const& hierarchy = *entry->hierarchy;
        if (hierarchy.source != entry->original) {
            status.derived_bytes += assets::mesh_geometry_bytes(*hierarchy.source);
        }
        status.derived_bytes +=
            hierarchy.ancestors.size() * sizeof(assets::GeometryGroup) + hierarchy.ancestor_indices.size() * sizeof(unsigned);
        status.derived_bytes += (hierarchy.fine_indices.size() + hierarchy.source_triangles.size()) * sizeof(unsigned);
        for (std::size_t i = 0; i < hierarchy.pages.size(); ++i) {
            auto const& page = hierarchy.pages[i];
            status.derived_bytes += page.groups.size() * sizeof(assets::GeometryGroup);
            auto const pinned = page.fallback_level();
            entry->selected[i] = pinned;
            if (!pinned) {
                continue;
            }
            ++stats.pages;
            stats.fallback_bytes += page.reductions.back().indices.size() * sizeof(unsigned);
            for (auto const& reduced : page.reductions) {
                status.derived_bytes += reduced.indices.size() * sizeof(unsigned);
            }
            if (feedback && entry->published) {
                auto const priority = entry->demand[i].current;
                if (priority > 0)
                    requests.push_back({entry, i, 0, priority / (entry->resident[i] < pinned ? .85 : 1.), true});
                continue;
            }
            // Refinement is immediate. Require 15% headroom to release an
            // existing level, matching the ordinary static mesh LOD policy.
            std::uint8_t desired = 0;
            while (desired < pinned) {
                auto const next = static_cast<std::uint8_t>(desired + 1U);
                auto const error = error_pixels(page, next, entry->demand[i].window);
                if (error > threshold) {
                    break;
                }
                if (next > entry->resident[i] && error > .85 * threshold) {
                    ++stats.retained;
                    break;
                }
                desired = next;
            }
            if (desired < pinned) {
                // A close page in the speculative turn window cannot evict
                // detail needed by a visible placement, even on a shared mesh.
                auto const error = error_pixels(page, pinned, entry->demand[i].current);
                bool const current = error > threshold;
                auto const priority =
                    (current ? error : error_pixels(page, pinned, entry->demand[i].window)) / (entry->resident[i] < pinned ? .85 : 1.);
                requests.push_back({entry, i, desired, priority, current});
            }
        }
    }
    for (auto const& request : requests) {
        if (feedback && request.entry->published) {
            ++stats.gpu_requests;
        } else {
            ++stats.cpu_requests;
        }
    }
    // A complete forest eliminates camera-dependent CPU admission. Only
    // expand demand if both the detail payload and rounded resource cost
    // fit, including one pinned allocation per source. Never displace a
    // visible request to preload an offscreen group.
    bool complete =
        resources && options.gpu_geometry && uses_mesh_clusters(options) && turn_radians > 0 && !stats.pending_sources && stats.pages > 0;
    if (complete) {
        constexpr std::size_t      alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        auto                       rounded = [](std::size_t bytes) { return (bytes + alignment - 1) & ~(alignment - 1); };
        std::size_t                all = 0, backing = 0, growth = 0;
        std::optional<std::size_t> feedback_remaining = PageFeedback::bytes;
        for (auto const* entry : order) {
            std::size_t pinned_bytes = 0;
            // Admission charges only new device backing. Reader-local budgets
            // still account for every selected range, shared or otherwise.
            auto const& shared = entry->directory;
            bool        shared_roots = true;
            if (feedback_remaining)
                feedback_remaining =
                    PageFeedback::remaining_after_source(*feedback_remaining, entry->hierarchy->pages.size(), entry->instances);
            for (std::size_t i = 0; i < entry->hierarchy->pages.size(); ++i) {
                auto const& page = entry->hierarchy->pages[i];
                pinned_bytes += page.bytes(page.fallback_level());
                if (shared_roots && !shared->find({i, page.fallback_level(), true, true, false}, entry->projection_scale))
                    shared_roots = false;
                if (page.fallback_level()) {
                    auto const bytes = page.bytes(0);
                    all += bytes;
                    backing += rounded(bytes);
                    if ((!entry->published || entry->resident[i] || entry->published->at(i)->partial) &&
                        !shared->find({i, 0, true, true, false}, entry->projection_scale))
                        growth += rounded(bytes);
                }
            }
            backing += rounded(pinned_bytes);
            if (!entry->published && !shared_roots)
                growth += rounded(pinned_bytes);
        }
        auto& device = resources->device();
        complete = all <= budget && feedback_remaining && backing <= backing_limit &&
                   (!growth || graphics::plan_admission(device.video_memory_budget(), device.optional_growth_limit(), {growth}).growth);
        if (complete) {
            requests.clear();
            for (auto* entry : order)
                for (std::size_t i = 0; i < entry->hierarchy->pages.size(); ++i)
                    if (entry->hierarchy->pages[i].fallback_level())
                        requests.push_back({entry, i, 0, 0., true});
        }
    }
    std::stable_sort(requests.begin(), requests.end(),
                     [](auto const& a, auto const& b) { return a.current != b.current ? a.current : a.priority > b.priority; });
    stats.requested = requests.size();
    // Reserve fixed page rows in publication order before ranking detail
    // by projected error. A rejected source draws its original mesh and
    // cannot consume any part of the detail budget.
    bool       denied = false;
    auto const reserve_rows = [&] {
        denied = false;
        if (!resources || order.empty() || order.front()->gpu_geometry) {
            return;
        }
        std::size_t rows = 0;
        for (auto* entry : order) {
            if (entry->route == Entry::Route::Recovered) {
                continue;
            }
            auto const count = entry->hierarchy->pages.size();
            if (fits_cpu_rows(rows, count, entry->instances)) {
                rows += count * entry->instances;
                entry->route = Entry::Route::Pages;
            } else {
                entry->route = Entry::Route::RowLimit;
                denied = true;
            }
        }
    };
    auto const admit_detail = [&] {
        reserve_rows();
        auto payload = stats.recovery_growth_bytes;
        stats.requested_bytes = 0;
        for (auto const& request : requests) {
            auto&       entry = *request.entry;
            auto const& page = entry.hierarchy->pages[request.page];
            stats.requested_bytes += page.bytes(request.desired);
            auto& selected = entry.selected[request.page];
            if (entry.route != Entry::Route::Pages) {
                selected = page.fallback_level();
                continue;
            }
            selected = request.desired;
            while (selected < page.fallback_level() && page.bytes(selected) > budget - payload) {
                ++selected;
            }
            if (selected != request.desired) {
                stats.fallback = MeshPageFallback::DetailBudget;
            }
            if (selected != page.fallback_level()) {
                payload += page.bytes(selected);
            }
        }
        return payload;
    };
    auto payload = admit_detail();
    // Replace a whole forest atomically. An exact source is one camera row,
    // never an extra draw layered on top of a degraded page. Equal page
    // products can belong to distinct immutable raster meshes, so price each
    // actual stream once even when many placements share the forest.
    if (resources && options.recover_mesh_detail && stats.fallback == MeshPageFallback::DetailBudget) {
        struct Recovery {
            std::size_t                                  growth = 0;
            bool                                         queued = false;
            std::unordered_set<assets::MeshAsset const*> streams;
        };
        std::unordered_map<Entry*, Recovery> candidates;
        std::vector<Entry*>                  priority;
        auto const                           queue_misses = [&] {
            priority.clear();
            for (auto const& request : requests) {
                auto* entry = request.entry;
                if (entry->route != Entry::Route::Pages || !misses_current(request)) {
                    continue;
                }
                auto& candidate = candidates[entry];
                if (!candidate.queued) {
                    candidate.queued = true;
                    priority.push_back(entry);
                }
            }
        };
        queue_misses();
        // Keep placement lookup outside the replay. A change in eligible
        // rows can also displace a previously funded request.
        if (denied && !priority.empty()) {
            for (auto const& request : requests) {
                auto* entry = request.entry;
                if (request.current && fits_cpu_rows(0, entry->hierarchy->pages.size(), entry->instances)) {
                    candidates.try_emplace(entry);
                }
            }
        }
        // Fixed map casters require source VB + IB on this publication, even
        // on a cold view. A rigid ray scene alone supplies neither stream.
        std::unordered_set<assets::MeshAsset const*> source_casters;
        if (!priority.empty() && status.demand && status.demand->shadows.quality == GeometryQuality::ExactSource) {
            for (auto const& row : world.sections)
                if (row.map_caster())
                    source_casters.insert(row.mesh.get());
        }
        for (auto const& [entry, index] : placements) {
            auto found = candidates.find(entry);
            if (found == candidates.end())
                continue;
            auto const* mesh = world.sections[index].mesh.get();
            if (!source_casters.contains(mesh)) {
                found->second.streams.insert(mesh);
            }
        }
        auto&      device = resources->device();
        auto const memory = device.video_memory_budget();
        auto const recover = [&](Entry& entry) {
            auto& candidate = candidates.at(&entry);
            candidate.queued = false;
            // Price each distinct stream once, only on its first miss.
            for (auto const* mesh : candidate.streams) {
                auto const live = resources->find_mesh(*mesh);
                if (live && live->vertices && live->indices) {
                    continue;
                }
                auto const minimum = mesh->vertices.size() * vertex_prefix + mesh->indices.size() * sizeof(unsigned);
                candidate.growth += minimum > budget - candidate.growth ? minimum : exact_mesh_backing(*mesh);
                if (candidate.growth > budget) {
                    break;
                }
            }
            candidate.streams.clear();
            std::size_t refund = 0;
            for (std::size_t i = 0; i < entry.selected.size(); ++i) {
                auto const& page = entry.hierarchy->pages[i];
                if (entry.selected[i] != page.fallback_level()) {
                    refund += page.bytes(entry.selected[i]);
                }
            }
            auto const required = stats.recovery_growth_bytes + candidate.growth;
            if (candidate.growth && (candidate.growth > budget - payload + refund || required > backing_limit || !memory ||
                                     !memory->budget_bytes || !device.optional_resources_enabled() ||
                                     !graphics::plan_admission(memory, device.optional_growth_limit(), {required}).growth)) {
                return false;
            }
            entry.route = Entry::Route::Recovered;
            payload = payload - refund + candidate.growth;
            stats.recovery_growth_bytes = required;
            for (std::size_t i = 0; i < entry.selected.size(); ++i) {
                entry.selected[i] = entry.hierarchy->pages[i].fallback_level();
            }
            return true;
        };
        while (!priority.empty()) {
            auto const before_recovery = payload;
            bool       recovered = false;
            for (auto* entry : priority) {
                recovered |= recover(*entry);
            }
            if (denied && recovered) {
                // A source leaves the row set permanently on every replay.
                // Recheck even the last newly eligible source for recovery.
                payload = admit_detail();
                queue_misses();
                continue;
            }
            // A retained source can release enough space for another
            // entire page. Reconsider those requests before compact branches.
            if (payload < before_recovery) {
                for (auto const& request : requests) {
                    auto&       entry = *request.entry;
                    auto const& page = entry.hierarchy->pages[request.page];
                    if (entry.route != Entry::Route::Pages || entry.selected[request.page] != page.fallback_level()) {
                        continue;
                    }
                    auto const bytes = page.bytes(request.desired);
                    if (bytes <= budget - payload) {
                        entry.selected[request.page] = request.desired;
                        payload += bytes;
                    }
                }
            }
            break;
        }
    }
    // Whole detail has first claim. Spend only the residual budget on
    // visible, still-unfunded branches, using the same stable priority order.
    // The carrier remains intact because it owns cross-page ancestors.
    if (payload < budget && !complete && resources && options.gpu_geometry && uses_mesh_clusters(options) &&
        stats.fallback == MeshPageFallback::DetailBudget) {
        for (auto const& request : requests) {
            if (!request.current || payload == budget)
                break;
            auto&       entry = *request.entry;
            auto const  i = request.page;
            auto const& page = entry.hierarchy->pages[i];
            auto const  available = budget - payload;
            if (entry.route != Entry::Route::Pages || request.desired || entry.selected[i] != page.fallback_level() ||
                page.ancestor_indices || page.groups.empty() || available <= page.bytes(page.fallback_level())) {
                continue;
            }
            if (entry.partial_cost.empty())
                entry.partial_cost.resize(entry.hierarchy->pages.size());
            auto& cost = entry.partial_cost[i];
            if (cost > available)
                continue;
            auto const                          prior = entry.published ? entry.published->at(i) : nullptr;
            std::shared_ptr<MeshPageDraw const> cut = prior && prior->partial && entry.published_scale == entry.projection_scale
                                                          ? prior
                                                          : cook_page(*entry.hierarchy, i, 0, true, entry.projection_scale, true);
            cost = cut ? assets::mesh_geometry_bytes(*cut->mesh) : SIZE_MAX;
            if (!cut || cost > available)
                continue;
            if (entry.staged_partial.empty())
                entry.staged_partial.resize(entry.hierarchy->pages.size());
            entry.staged_partial[i] = std::move(cut);
            entry.selected[i] = 0;
            payload += cost;
        }
    }
    // A funded GPU subtree already contains its coarse cut. Keep it
    // resident on turns away from detail when no fresh allocation is
    // needed. Never let speculative retention compete with admission,
    // a reduced budget, a changed source or an under-pressure device.
    if (interactive && resources && options.gpu_geometry && !complete && payload < budget && stats.fallback == MeshPageFallback::None &&
        !stats.pending_sources &&
        std::ranges::all_of(
            order, [](auto* entry) { return entry->published && entry->clusters; }) &&
        std::ranges::all_of(requests, [](auto const& request) { return request.entry->resident[request.page] == request.desired; })) {
        auto&      device = resources->device();
        auto const memory = device.video_memory_budget();
        if (memory && memory->budget_bytes > memory->usage_bytes && memory->budget_bytes - memory->usage_bytes >= backing_limit &&
            device.optional_resources_enabled()) {
            for (auto* entry : order) {
                for (std::size_t i = 0; i < entry->resident.size(); ++i) {
                    // A mixed page shares level zero's source identity, but
                    // retaining it as a full page would allocate a new cut.
                    if (entry->resident[i] != 0 || entry->published->at(i)->partial || !entry->selected[i])
                        continue;
                    auto const bytes = entry->hierarchy->pages[i].bytes(0);
                    if (bytes > budget - payload)
                        continue;
                    entry->selected[i] = 0;
                    payload += bytes;
                    ++stats.retained;
                    requests.push_back({entry, i, 0, 0., false});
                    ++stats.requested;
                    stats.requested_bytes += bytes;
                }
            }
        }
    }

    for (auto& request : requests) {
        auto const& entry = *request.entry;
        stats.admitted += entry.selected[request.page] != entry.hierarchy->pages[request.page].fallback_level();
        auto const& previous = request.entry->published;
        request.was_partial = previous && previous->at(request.page)->partial;
    }
    if (resources && !order.empty()) {
        auto& spare_ = resources->retired_page_;
        if (spare_ && spare_->source.expired())
            spare_.reset();
        auto const before = resources->device().gpu_memory_snapshot();
        if (!before.local || before.local->headroom_bytes() < backing_limit || !resources->device().optional_resources_enabled())
            spare_.reset();
        std::size_t alive = before.subsystem(page_group).allocated_bytes;
        // RenderScene allocates new exact streams after this page batch.
        // Reserve their share of both device headroom and the growth cap
        // before any other source can spend the same bytes on refinements.
        std::size_t growth_remaining = resources->device().optional_growth_limit();
        if (stats.recovery_growth_bytes) {
            growth_remaining = before.local ? std::min<std::size_t>(growth_remaining, before.local->headroom_bytes()) : 0;
            growth_remaining -= std::min(growth_remaining, stats.recovery_growth_bytes);
        }
        // Preserve atomic admission per source, then enqueue every funded
        // range in one queue submission. No partial publication may survive
        // an allocation, staging or submission failure.
        std::vector<PendingMeshPage> uploads;
        std::size_t                  feedback_remaining = PageFeedback::bytes;
        try {
            for (auto* entry : order)
                publish(*entry, *resources, uses_mesh_clusters(options), result, alive, growth_remaining, feedback_remaining, uploads,
                        yield_detail);
            if (!uploads.empty())
                upload_pages(*resources, uploads, result);
            // Publish only after the entire upload batch is queued. A failed
            // batch must never make an uninitialized range discoverable.
            for (auto const& upload : uploads) {
                auto& draw = *upload.draw;
                draw.resource->page_generation = draw.generation;
                auto const* entry = order.at(upload.source);
                draw.directory->draws[{upload.group, draw.level, entry->gpu_geometry, entry->clusters, draw.partial}] = upload.draw;
            }
        } catch (...) {
            entries_.clear();
            throw;
        }
        auto const memory = resources->device().gpu_memory_snapshot();
        stats.peak_bytes = memory.subsystem(page_group).peak_allocated_bytes;
        if (!memory.local || memory.local->headroom_bytes() < backing_limit || result.retry_admission)
            spare_.reset();
        stats.spare_bytes = spare_ ? spare_->bytes : 0;
    }
    for (auto const& request : requests) {
        auto const& entry = *request.entry;
        auto const& page = entry.hierarchy->pages[request.page];
        auto const  level = entry.selected[request.page];
        if ((resources && !entry.published) || level == page.fallback_level()) {
            ++stats.over_budget;
            if (request.current && (!resources || entry.published))
                ++stats.unmet_pages;
            continue;
        }
        bool const partial = resources && entry.published->at(request.page)->partial;
        stats.resident_bytes += partial ? assets::mesh_geometry_bytes(*entry.published->at(request.page)->mesh) : page.bytes(level);
        stats.partial_pages += partial;
        stats.loads += entry.resident[request.page] != level || partial != request.was_partial;
        stats.degraded += level != request.desired || partial;
        if (partial ? request.current : misses_current(request))
            ++stats.unmet_pages;
        ++stats.resident;
    }
    stats.fully_resident = complete && stats.resident == stats.pages && stats.fallback == MeshPageFallback::None;
    for (auto* entry : order) {
        entry->level = 0;
        entry->staged_partial.clear();
        status.derived_bytes +=
            entry->partial_cost.capacity() * sizeof(std::size_t) + entry->staged_partial.capacity() * sizeof(MeshPageSet::value_type);
        if (resources) {
            if (!entry->published) {
                continue;
            }
            entry->resident = entry->selected;
            for (std::size_t i = 0; i < entry->pinned.size(); ++i) {
                auto const& pinned = entry->pinned[i];
                status.derived_bytes += draw_bytes(*pinned);
                auto const& active = entry->published->at(i);
                if (active != pinned) {
                    status.derived_bytes += draw_bytes(*active);
                }
            }
        } else if (!entry->assembled || entry->selected != entry->resident) {
            entry->assembled = assets::assemble_mesh_pages(*entry->hierarchy, entry->selected);
            entry->resident = entry->selected;
            entry->clustered.reset();
        }
        if (entry->assembled && entry->assembled != entry->hierarchy->source) {
            status.derived_bytes += assets::mesh_geometry_bytes(*entry->assembled);
        }
        for (std::size_t i = 0; i < entry->resident.size(); ++i) {
            // Bound mixed-cut error by the enclosing pinned root.
            auto const level =
                resources && entry->published->at(i)->partial ? entry->hierarchy->pages[i].fallback_level() : entry->resident[i];
            if (!entry->hierarchy->pages[i].reductions.empty()) {
                ++stats.level_counts.at(level);
                entry->level = std::max(entry->level, static_cast<unsigned>(level));
                status.maximum_error_pixels =
                    std::max(status.maximum_error_pixels, error_pixels(entry->hierarchy->pages[i], level, entry->demand[i].window));
            }
        }
        if (!resources && uses_mesh_clusters(options) && assets::static_mesh_candidate(*entry->assembled)) {
            if (!entry->clustered) {
                entry->clustered = std::make_shared<assets::ClusteredMesh const>(assets::build_mesh_clusters(entry->assembled));
            }
            status.derived_bytes +=
                assets::mesh_geometry_bytes(*entry->clustered->mesh) + entry->clustered->clusters.size() * sizeof(assets::MeshCluster);
        } else {
            entry->clustered.reset();
        }
    }
    // Include all competitors, even outside the initial frustum. The GPU
    // tests the actual camera and needs no child vertices or indirect draw.
    if (deferred && turn_radians > 0 && !stats.pending_sources && stats.pages && !stats.fully_resident) {
        auto                                  batch = std::make_shared<PageFeedback>();
        std::vector<std::vector<std::size_t>> indices(order.size());
        for (auto const& [entry, index] : placements)
            if (entry->published)
                indices[entry->source_order].push_back(index);
        batch->candidates.reserve(stats.page_rows);
        for (auto const* entry : order) {
            if (!entry->published)
                continue;
            auto const source = static_cast<unsigned>(entry->source_order);
            for (unsigned i = 0; i < entry->hierarchy->pages.size(); ++i) {
                auto const& page = entry->hierarchy->pages[i];
                if (!page.fallback_level())
                    continue;
                local_box.min = page.bounds.min;
                local_box.max = page.bounds.max;
                auto const& draw = *entry->published->at(i);
                batch->ranges.push_back({static_cast<unsigned>(batch->candidates.size()), static_cast<unsigned>(indices[source].size()),
                                         source, i, page.error(1) * entry->projection_scale, draw.pinned || draw.partial ? 0U : 1U});
                for (auto const index : indices[source]) {
                    auto const transform = XMLoadFloat4x4(&world.sections[index].transform);
                    auto const box = scene::mesh_bounds(local_box, transform);
                    batch->candidates.push_back({box.min, box.max});
                }
            }
        }
        if (!batch->candidates.empty()) {
            stats.watched_pages = batch->candidates.size();
            result.feedback = std::move(batch);
        }
    }
    for (auto const& [source, i] : placements) {
        auto const& entry = *source;
        auto const& section = world.sections[i];
        if (resources) {
            if (entry.published) {
                ++stats.routing.paged;
            } else if (entry.route == Entry::Route::Recovered) {
                ++stats.routing.recovered;
            } else if (!entry.hierarchy) {
                ++stats.routing.pending;
            } else if (entry.hierarchy->pages.empty()) {
                ++stats.routing.fragmented;
            } else {
                ++stats.routing.admission;
            }
        }
        auto const& mesh = resources ? section.mesh : entry.clustered ? entry.clustered->mesh : entry.assembled;
        auto&       choice = result.choices[i];
        choice.level = entry.level;
        choice.mesh = mesh;
        choice.clusters = entry.clustered;
        choice.pages = entry.published;
        ++status.eligible_sections;
        status.coarsened_sections += entry.level != 0;
        status.source_triangles += section.mesh->indices.size() / 3;
        if (entry.published) {
            // Sum the command ranges once per source below.
            continue;
        }
        status.rendered_triangles += mesh->indices.size() / 3;
        if (entry.clustered)
            status.cluster_instances += entry.clustered->clusters.size();
    }
    for (auto const* source : order) {
        if (source->published) {
            for (auto const& page : *source->published) {
                status.rendered_triangles +=
                    source->instances * terminal_indices(page->clusters.get(), static_cast<unsigned>(page->mesh->indices.size())) / 3;
                status.cluster_instances += page->clusters ? source->instances * page->clusters->clusters.size() : 0;
            }
        }
    }
}
} // namespace tajs::renderer
