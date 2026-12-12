#include "engine/renderer/geometry/mesh_pages.h"

#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tajs::renderer {
namespace {
using namespace DirectX;

bool in_view(scene::Bounds const& box, FXMMATRIX view_projection) {
    // Reject only when every corner lies outside the same clip plane.
    unsigned outside = 63U;
    for (unsigned i = 0; i < 8; ++i) {
        XMFLOAT4 p{};
        XMStoreFloat4(&p, XMVector3Transform(
                              XMVectorSet(i & 1 ? box.max.x : box.min.x, i & 2 ? box.max.y : box.min.y, i & 4 ? box.max.z : box.min.z, 1),
                              view_projection));
        outside &= (p.x < -p.w ? 1U : 0U) | (p.x > p.w ? 2U : 0U) | (p.y < -p.w ? 4U : 0U) | (p.y > p.w ? 8U : 0U) | (p.z < 0 ? 16U : 0U) |
                   (p.z > p.w ? 32U : 0U);
        if (outside == 0) {
            return true;
        }
    }
    return false;
}
} // namespace

void MeshPageCache::select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                           FrameOptions const& options, MeshLodSelection& result) {
    if (!options.mesh_page_budget_kib || options.output == Output::PathReference || width == 0 || height == 0) {
        entries_.clear();
        return;
    }
    auto&             status = result.status;
    auto&             stats = status.paging;
    auto const        view_projection = camera.view() * camera.projection(static_cast<float>(width) / static_cast<float>(height));
    std::size_t const budget = std::size_t{options.mesh_page_budget_kib} * 1024;
    double const      threshold = options.static_mesh_lod_error_pixels > 0 ? options.static_mesh_lod_error_pixels : 1.;
    for (auto& pair : entries_) {
        pair.second.seen = false;
    }
    // Preserve first-seen scene order as the tie-breaker, independent of
    // allocation addresses and hash table iteration order.
    std::vector<Entry*>               order;
    scene::EvaluatedStaticMeshSection proxy;
    assets::MeshAsset                 local_box;
    for (auto const& section : world.sections) {
        if (!mesh_lod_candidate(section) || section.mesh->indices.size() < 3U * 1024U) {
            continue;
        }
        auto& entry = entries_[section.mesh.get()];
        if (!entry.original) {
            entry.hierarchy = assets::build_mesh_pages(section.mesh);
            entry.original = section.mesh;
            entry.resident.resize(entry.hierarchy.pages.size());
        }
        auto const& pages = entry.hierarchy.pages;
        if (!entry.seen) {
            entry.seen = true;
            order.push_back(&entry);
            entry.errors.assign(pages.size(), 0.);
            entry.requested.assign(pages.size(), 0);
        }
        proxy.transform = section.transform;
        auto const transform = XMLoadFloat4x4(&section.transform);
        for (std::size_t i = 0; i < pages.size(); ++i) {
            auto const& page = pages[i];
            if (page.fallback_indices.empty()) {
                continue;
            }
            local_box.min = page.bounds.min;
            local_box.max = page.bounds.max;
            proxy.bounds = scene::mesh_bounds(local_box, transform);
            if (in_view(proxy.bounds, view_projection)) {
                auto const error = mesh_projected_error(proxy, camera, width, height, page.error_m);
                entry.errors[i] = std::max(entry.errors[i], error);
            }
        }
    }
    std::erase_if(entries_, [](auto const& pair) { return !pair.second.seen; });

    struct Request {
        Entry*      entry;
        std::size_t page;
        double      priority;
    };
    std::vector<Request> requests;
    for (auto* entry : order) {
        auto const& hierarchy = entry->hierarchy;
        if (hierarchy.source != entry->original) {
            status.derived_bytes += assets::mesh_geometry_bytes(*hierarchy.source);
        }
        status.derived_bytes += hierarchy.fine_indices.size() * sizeof(unsigned);
        for (std::size_t i = 0; i < hierarchy.pages.size(); ++i) {
            auto const& page = hierarchy.pages[i];
            if (page.fallback_indices.empty()) {
                continue;
            }
            ++stats.pages;
            stats.fallback_bytes += page.fallback_indices.size() * sizeof(unsigned);
            double const priority = entry->errors[i] / (entry->resident[i] ? .85 : 1.);
            if (priority > threshold) {
                requests.push_back({entry, i, priority});
            }
        }
    }
    status.derived_bytes += stats.fallback_bytes;
    std::stable_sort(requests.begin(), requests.end(), [](auto const& a, auto const& b) { return a.priority > b.priority; });
    stats.requested = requests.size();
    for (auto const& request : requests) {
        auto&      entry = *request.entry;
        auto const bytes = entry.hierarchy.pages[request.page].fine_bytes();
        if (bytes > budget - stats.resident_bytes) {
            ++stats.over_budget;
            continue;
        }
        entry.requested[request.page] = 1;
        stats.resident_bytes += bytes;
        stats.loads += entry.resident[request.page] == 0;
        ++stats.resident;
    }
    for (auto* entry : order) {
        if (!entry->assembled || entry->requested != entry->resident) {
            entry->assembled = assets::assemble_mesh_pages(entry->hierarchy, entry->requested);
            entry->resident = entry->requested;
            entry->clustered.reset();
        }
        if (entry->assembled != entry->hierarchy.source) {
            status.derived_bytes += assets::mesh_geometry_bytes(*entry->assembled);
        }
        entry->level = 0;
        for (std::size_t i = 0; i < entry->resident.size(); ++i) {
            if (!entry->resident[i] && !entry->hierarchy.pages[i].fallback_indices.empty()) {
                entry->level = 1;
                status.maximum_error_pixels = std::max(status.maximum_error_pixels, entry->errors[i]);
            }
        }
        if (uses_mesh_clusters(options) && assets::static_mesh_candidate(*entry->assembled)) {
            if (!entry->clustered) {
                entry->clustered = std::make_shared<assets::ClusteredMesh const>(assets::build_mesh_clusters(entry->assembled));
            }
            status.derived_bytes +=
                assets::mesh_geometry_bytes(*entry->clustered->mesh) + entry->clustered->clusters.size() * sizeof(assets::MeshCluster);
        } else {
            entry->clustered.reset();
        }
    }
    for (std::size_t i = 0; i < world.sections.size(); ++i) {
        auto const& section = world.sections[i];
        auto const  found = entries_.find(section.mesh.get());
        if (found == entries_.end() || !mesh_lod_candidate(section)) {
            continue;
        }
        auto const& entry = found->second;
        auto const& mesh = entry.clustered ? entry.clustered->mesh : entry.assembled;
        result.choices[i] = {section.mesh.get(), section.id, section.primitive, entry.level, mesh, entry.clustered};
        ++status.eligible_sections;
        status.coarsened_sections += entry.level != 0;
        status.source_triangles += section.mesh->indices.size() / 3;
        status.rendered_triangles += mesh->indices.size() / 3;
        if (entry.clustered) {
            status.cluster_instances += entry.clustered->clusters.size();
        }
    }
}
} // namespace tajs::renderer
