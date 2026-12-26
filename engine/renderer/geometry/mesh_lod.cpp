#include "engine/renderer/geometry/mesh_lod.h"

#include "engine/renderer/geometry/geometry_contract.h"
#include "engine/renderer/geometry/geometry_correspondence.h"
#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/renderer/geometry/vertex_stream.h"
#include "engine/scene/document.h"
#include "engine/assets/virtual_geometry_product.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"

#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"
#include <atomic>
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace tajs::renderer {
std::size_t exact_mesh_backing(assets::MeshAsset const& mesh) {
    // Match RenderScene's broadcast layout. Account for independent VB
    // and IB alignment even when the uploader can pool several sources.
    constexpr auto rounded = [](std::size_t bytes) {
        constexpr std::size_t alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        return (bytes + alignment - 1) & ~(alignment - 1);
    };
    auto const count = mesh.vertices.size();
    bool const packed = count >= 4096 && uniform_vertex_tail(mesh.vertices);
    return rounded(packed ? count * vertex_prefix + vertex_tail : count * sizeof(assets::MeshVertex)) +
           rounded(mesh.indices.size() * sizeof(unsigned));
}

float geometry_transform_scale(DirectX::FXMMATRIX transform) {
    using namespace DirectX;
    // The Frobenius norm also bounds sheared transforms. Shared sources
    // use the largest placement scale and per-instance nearest depth.
    auto const norm = XMVector3Dot(transform.r[0], transform.r[0]) + XMVector3Dot(transform.r[1], transform.r[1]) +
                      XMVector3Dot(transform.r[2], transform.r[2]);
    return std::sqrt(XMVectorGetX(norm));
}

float geometry_focal_pixels(scene::Camera const& camera, unsigned width, unsigned height) {
    using namespace DirectX;
    auto const  projection = camera.projection(float(width) / float(height));
    float const focal =
        .5F * std::max(float(width) * std::abs(XMVectorGetX(projection.r[0])), float(height) * std::abs(XMVectorGetY(projection.r[1])));
    // A depth displacement also moves a visible point radially. The
    // projection Jacobian's spectral norm is bounded by hypot(focal,
    // pixel radius) / nearest W. The viewport corner bounds that radius.
    if (camera.projection_kind == scene::CameraProjection::Orthographic)
        return focal;
    return std::hypot(focal, .5F * std::hypot(float(width), float(height)));
}

bool needs_mesh_lods(FrameOptions const& options) { return geometry_provider(options) != GeometryProvider::ExactIndexed; }

bool MeshLodWindow::covers(scene::Camera const& next, unsigned w, unsigned h, FrameOptions const& options, bool shadow_maps) const {
    if (path_mesh_error_m != options.path_mesh_error_m || mapped_shadows != shadow_maps ||
        match_camera_geometry != options.match_camera_geometry)
        return false;
    if (path_mesh_error_m > 0)
        return needs_mesh_lods(options) && uses_mesh_clusters(options) == clusters;
    float const distance = translation_m;
    // The sum of Euler deltas bounds the total rotation angle.
    return recover_mesh_detail == options.recover_mesh_detail && gpu_geometry == options.gpu_geometry && width == w && height == h &&
           needs_mesh_lods(options) && options.static_mesh_lod_error_pixels == error_pixels && options.mesh_page_budget_kib == budget_kib &&
           uses_mesh_clusters(options) == clusters &&
           (view_independent || std::hypot(camera.position.x - next.position.x, camera.position.y - next.position.y,
                                           camera.position.z - next.position.z) <= distance) &&
           camera.near_distance_m == next.near_distance_m && camera.far_distance_m == next.far_distance_m &&
           camera.projection_kind == next.projection_kind && camera.vertical_fov_degrees == next.vertical_fov_degrees &&
           camera.aspect_ratio == next.aspect_ratio && camera.orthographic_width_m == next.orthographic_width_m &&
           camera.orthographic_height_m == next.orthographic_height_m && camera.reflected_y == next.reflected_y &&
           (view_independent ||
            std::abs(camera.yaw - next.yaw) + std::abs(camera.pitch - next.pitch) + std::abs(camera.roll - next.roll) <= turn_radians);
}

bool mesh_lod_candidate(scene::EvaluatedStaticMeshSection const& row, GeometryRouting* rejected) {
    auto reject = [&](std::size_t GeometryRouting::* counter) {
        if (rejected)
            ++(rejected->*counter);
        return false;
    };
    if (!row.readers.camera)
        return reject(&GeometryRouting::fixed_only);
    if (row.terrain_lods)
        return reject(&GeometryRouting::terrain);
    if (!row.mesh || row.mesh->topology != assets::MeshTopology::Triangles)
        return reject(&GeometryRouting::topology);
    if (row.static_mesh_lod)
        return reject(&GeometryRouting::preselected);
    // A positional error bound cannot certify cutout coverage or ordered interface crossings.
    if (requires_exact_surface(row))
        return reject(&GeometryRouting::material);
    if (!assets::static_mesh_candidate(*row.mesh)) {
        auto const& mesh = *row.mesh;
        bool const  dynamic = mesh.deformation_active || !mesh.skin_vertices.empty() || !mesh.skin_influences.empty() ||
                              !mesh.morph_targets.empty() || !mesh.previous_positions.empty();
        return reject(dynamic ? &GeometryRouting::dynamic : &GeometryRouting::small_meshes);
    }
    return true;
}

namespace {
struct PositionHash {
    size_t operator()(std::array<unsigned, 3> const& p) const noexcept { return p[0] ^ std::rotl(p[1], 11) ^ std::rotl(p[2], 22); }
};
std::shared_ptr<std::vector<unsigned> const> position_indices(assets::MeshAsset const& mesh) {
    std::unordered_map<std::array<unsigned, 3>, unsigned, PositionHash> first;
    first.reserve(mesh.vertices.size());
    auto indices = std::make_shared<std::vector<unsigned>>();
    indices->reserve(mesh.indices.size());
    bool changed = false;
    for (auto index : mesh.indices) {
        auto       key = std::bit_cast<std::array<unsigned, 3>>(mesh.vertices[index].position);
        auto const representative = first.try_emplace(key, index).first->second;
        changed |= representative != index;
        indices->push_back(representative);
    }
    return changed ? indices : nullptr;
}
} // namespace

// Repeated placements can exhaust the page-row budget even when their
// unique geometry fits easily. Collapse the forest into two complete cuts
// per source. Only alternative indices count against the detail budget.
// Overflow in the indirect layout always retains the exact prefix.
bool MeshLodCache::select_instances(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                                    unsigned detail_kib, MeshLodSelection& result) {
    if (!resources_ || !width || !height || world.sections.size() <= dense_instance_threshold ||
        !resources_->device().optional_resources_enabled())
        return false;
    struct Placement {
        std::shared_ptr<assets::MeshAsset const> source;
        unsigned                                 count = 0;
        float                                    scale = 0;
    };
    std::unordered_map<assets::MeshAsset const*, std::size_t> lookup;
    std::vector<Placement>                                    order;
    std::size_t                                               base = 0, eligible = 0;
    using namespace DirectX;
    for (auto const& row : world.sections) {
        if (!mesh_lod_candidate(row))
            continue;
        auto [it, fresh] = lookup.try_emplace(row.mesh.get(), order.size());
        if (fresh) {
            base += assets::mesh_geometry_bytes(*row.mesh);
            if (base > mesh_page_backing_limit)
                return false;
            order.push_back({row.mesh});
        }
        auto& placement = order[it->second];
        placement.scale = std::max(placement.scale, geometry_transform_scale(XMLoadFloat4x4(&row.transform)));
        ++placement.count;
        ++eligible;
    }
    if (eligible <= dense_instance_threshold || eligible < order.size() * 4)
        return false;
    auto&       device = resources_->device();
    std::size_t remaining = std::min<std::size_t>(detail_kib * 1024ULL, base);
    auto const admission = graphics::plan_admission(device.video_memory_budget(), device.optional_growth_limit(), {2 * (base + remaining)});
    if (!admission.growth)
        return false;
    std::stable_sort(order.begin(), order.end(), [](auto const& a, auto const& b) { return a.count > b.count; });
    float const focal = geometry_focal_pixels(camera, width, height);
    float const target = result.status.demand->camera.error_pixels;
    auto const  cache = assets::derived_data_options();
    auto&       status = result.status;
    status.resident_instances = true;
    if (!detail_kib) {
        // The original mesh covers every reader. Avoid building a second
        // stream while another reader has priority for optional backing.
        instance_sources_.clear();
        status.paging.fallback = MeshPageFallback::ResidencyPriority;
        for (auto const& row : world.sections) {
            if (!mesh_lod_candidate(row, &status.paging.routing))
                continue;
            ++status.paging.routing.admission;
            ++status.eligible_sections;
            status.source_triangles += row.mesh->indices.size() / 3;
        }
        status.rendered_triangles = status.source_triangles;
        return true;
    }
    std::erase_if(instance_sources_, [&](auto const& item) { return !lookup.contains(item.first); });
    for (auto const& item : order) {
        auto const& source = item.source;
        auto&       entry = instance_sources_[source.get()];
        if (!entry.source) {
            entry.source = source;
            auto const  cooked = assets::virtual_geometry_product(source, cache);
            std::size_t count = 0;
            for (auto const& group : cooked.groups) {
                if (group.parent == ~0U) {
                    count += group.index_count;
                    entry.error = std::max(entry.error, group.error_m);
                }
            }
            if (count && count < source->indices.size() && count + source->indices.size() <= UINT32_MAX) {
                auto mesh = std::make_shared<assets::MeshAsset>(*source);
                mesh->indices.reserve(source->indices.size() + count);
                for (auto const& group : cooked.groups) {
                    if (group.parent != ~0U)
                        continue;
                    auto indices = std::span(cooked.mesh->indices).subspan(group.first_index, group.index_count);
                    mesh->indices.insert(mesh->indices.end(), indices.begin(), indices.end());
                }
                auto const exact = static_cast<unsigned>(source->indices.size());
                auto       draws = std::make_shared<assets::ClusteredMesh>();
                draws->mesh = std::move(mesh);
                draws->clusters = {{source->min, source->max, 0, exact, 0, 1},
                                   {source->min, source->max, exact, static_cast<unsigned>(count)}};
                draws->clusters.back().shadow_error_m = entry.error;
                entry.draws = std::move(draws);
            }
        }
        if (!entry.draws)
            continue;
        status.derived_bytes += assets::mesh_geometry_bytes(*entry.draws->mesh);
        auto const bytes = entry.draws->clusters.back().index_count * sizeof(unsigned);
        if (bytes > remaining) {
            lookup.at(source.get()) = SIZE_MAX;
            continue;
        }
        remaining -= bytes;
        status.replacement_bytes += bytes;
        float const threshold = std::max(std::numeric_limits<float>::epsilon(), entry.error * item.scale * focal / target);
        if (entry.draws->clusters.back().refine_below_w != threshold) {
            auto updated = std::make_shared<assets::ClusteredMesh>(*entry.draws);
            updated->clusters.back().refine_below_w = threshold;
            entry.draws = std::move(updated);
        }
    }
    // Reserve replacements first. Coverage streams only use leftover
    // budget. The fixed readers still use the original source.
    for (auto const& item : order) {
        auto& entry = instance_sources_.at(item.source.get());
        if (!entry.draws || lookup.at(item.source.get()) == SIZE_MAX)
            continue;
        auto const bytes = entry.draws->mesh->indices.size() * sizeof(unsigned);
        bool const eligible = item.count > 1 && bytes <= remaining;
        if (eligible && !entry.checked_coverage) {
            entry.position_indices = position_indices(*entry.draws->mesh);
            entry.checked_coverage = true;
        }
        auto const coverage = eligible ? entry.position_indices : nullptr;
        if (entry.draws->position_indices != coverage) {
            auto updated = std::make_shared<assets::ClusteredMesh>(*entry.draws);
            // The immutable raster allocation is keyed by mesh identity.
            if (entry.draws->position_indices || entry.published)
                updated->mesh = std::make_shared<assets::MeshAsset>(*entry.draws->mesh);
            updated->position_indices = coverage;
            entry.draws = std::move(updated);
        }
        entry.published = true;
        if (coverage) {
            remaining -= bytes;
            status.coverage_index_bytes += bytes;
        }
        if (entry.position_indices)
            status.derived_bytes += bytes;
    }
    for (std::size_t i = 0; i < world.sections.size(); ++i) {
        auto const& row = world.sections[i];
        if (!mesh_lod_candidate(row, &status.paging.routing)) {
            continue;
        }
        ++status.eligible_sections;
        status.source_triangles += row.mesh->indices.size() / 3;
        auto const& entry = instance_sources_.at(row.mesh.get());
        if (entry.draws && lookup.at(row.mesh.get()) != SIZE_MAX) {
            result.choices[i].mesh = entry.draws->mesh;
            result.choices[i].clusters = entry.draws;
            status.cluster_instances += 2;
            ++status.paging.routing.dense;
        } else if (entry.draws)
            ++status.paging.routing.admission;
        else
            ++status.paging.routing.no_reduction;
    }
    status.rendered_triangles = status.source_triangles;
    return true;
}

namespace {
// Bound projection for every camera rotation. At a visible endpoint
// z >= distance / secant and |(x,y)/z| <= tan(diagonal half FOV).
// The other endpoint can be up to error closer in depth. Bounding the
// finite difference avoids approximating large displacements by a derivative.
double radial_error(scene::EvaluatedStaticMeshSection const& section, scene::Camera const& camera, unsigned width, unsigned height,
                    float local_error) {
    using namespace DirectX;
    if (!width || !height)
        return std::numeric_limits<double>::infinity();
    auto const   eye = XMLoadFloat3(&camera.position);
    auto const   closest = XMVectorClamp(eye, XMLoadFloat3(&section.bounds.min), XMLoadFloat3(&section.bounds.max));
    double const distance = XMVectorGetX(XMVector3Length(closest - eye)) - MeshLodWindow::translation_m;
    XMFLOAT4X4   p{};
    XMStoreFloat4x4(&p, camera.projection(static_cast<float>(width) / height));
    double const focal = .5 * std::max(width * std::abs(p._11), height * std::abs(p._22));
    double const error = double(local_error) * geometry_transform_scale(XMLoadFloat4x4(&section.transform));
    if (camera.projection_kind == scene::CameraProjection::Orthographic) {
        // The entire near rectangle sweeps this radius over all rotations.
        // Outside it a visible point cannot cross the near plane within
        // the simplification error, even at a corner of the viewport.
        double const radius = std::hypot(1. / p._11, 1. / p._22, double(camera.near_distance_m));
        return distance > radius + error ? focal * error : std::numeric_limits<double>::infinity();
    }
    double const secant = std::hypot(1., 1. / p._11, 1. / p._22);
    double const depth = distance / secant - error;
    return depth > camera.near_distance_m ? focal * secant * error / depth : std::numeric_limits<double>::infinity();
}

// An exact indexed source is a complete cut. For small interactive worlds,
// publishing thousands of individually rounded page resources and BLASes
// would cost more than keeping the entire immutable source set available.
// Count shared meshes once and never borrow space from the pinned fallback.
bool exact_sources_fit(scene::RenderWorldSnapshot const& world, FrameOptions const& options, RenderResources& resources) {
    auto& device = resources.device();
    if (!device.optional_resources_enabled())
        return false;
    auto const budget = std::min<std::size_t>(mesh_page_backing_limit, std::size_t{options.mesh_page_budget_kib} * 1024);
    std::unordered_set<assets::MeshAsset const*> seen;
    std::size_t                                  minimum = 0;
    bool                                         pageable = false;
    for (auto const& row : world.sections) {
        if (!mesh_lod_candidate(row) || !seen.insert(row.mesh.get()).second)
            continue;
        pageable |= row.mesh->indices.size() >= 3U * page_min_triangles;
        minimum += row.mesh->vertices.size() * vertex_prefix + row.mesh->indices.size() * sizeof(unsigned);
        if (minimum > budget)
            return false;
    }
    if (!pageable)
        return false;
    std::size_t remaining = budget, growth = 0;
    for (auto const* mesh : seen) {
        auto const bytes = exact_mesh_backing(*mesh);
        if (bytes > remaining)
            return false;
        remaining -= bytes;
        if (uses_mesh_clusters(options) || !resources.find_mesh(*mesh))
            growth += bytes;
    }
    return !growth || graphics::plan_admission(device.video_memory_budget(), device.optional_growth_limit(), {growth}).growth;
}
}

MeshLodSelection MeshLodCache::select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                                      FrameOptions const& options, std::span<MeshChoice const> previous, float turn_radians,
                                      bool interactive, MeshReaderRequest readers) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.SelectGeometry", diagnostics::Category::Scene);
    MeshLodSelection result;
    auto&            status = result.status;
    auto const       demand = readers.demand(options);
    status.demand = demand;
    bool const indexed = demand.provider == GeometryProvider::ExactIndexed;
    if (indexed) {
        instance_sources_.clear();
        entries_.clear();
        pages_ = {};
        // A single immutable source cut is implicit. Avoid an O(placements)
        // parallel choice table and a second World copy for this common case.
        if (readers.terrain_levels.empty() || options.output == Output::PathReference)
            return result;
    }
    for (auto& pair : entries_)
        pair.second.seen = false;
    result.choices.reserve(world.sections.size());
    for (auto const& section : world.sections) {
        auto& choice = result.choices.emplace_back();
        choice.source = section.mesh.get();
        choice.key = section.surface_key();
        choice.terrain = section.terrain_lods.get();
    }
    auto const resolve_cuts = [&] {
        auto terrain = readers.terrain_levels;
        for (std::size_t i = 0; i < result.choices.size(); ++i) {
            auto&       choice = result.choices[i];
            auto const& section = world.sections[i];
            if (choice.terrain && !readers.terrain_levels.empty()) {
                if (terrain.empty())
                    throw std::invalid_argument("Missing terrain cut for geometry demand.");
                choice.level = terrain.front();
                terrain = terrain.subspan(1);
            }
            bool const alternative =
                choice.terrain ? choice.level != 0 : choice.pages || (choice.mesh && choice.mesh.get() != choice.source);
            // Clustering alone permutes triangles. Share that exact indexed
            // stream when a complete remap exists. Mixed LOD and dense
            // alternatives can contain proxy suffixes and stay separate.
            bool const reordered = choice.clusters && !choice.pages && !choice.level && choice.source_triangles && choice.source &&
                                   choice.source_triangles->size() == choice.source->indices.size() / 3;
            auto       placement = demand;
            if (choice.terrain && options.output != Output::PathReference && section.terrain_lod_error_pixels > 0.F)
                placement.camera = {GeometryQuality::ProjectedError, graphics::MemorySubsystem::MeshPages,
                                    section.terrain_lod_error_pixels};
            choice.cuts = placement.resolve(section.membership(), alternative, reordered);
            // Terrain owns its own evaluated chunk selection. A reduced static
            // mesh cannot stand in for the missing source of a fixed reader.
            if (!choice.terrain && (choice.cuts->shadows == GeometryCut::Source || choice.cuts->rays == GeometryCut::Source) &&
                (section.mesh_page || has_proxy_triangles(section)))
                throw std::invalid_argument("Exact geometry requires the evaluated source section.");
        }
        if (!terrain.empty())
            throw std::invalid_argument("Unexpected terrain cut for geometry demand.");
    };
    if (indexed) {
        resolve_cuts();
        return result;
    }
    bool const fixed = demand.provider == GeometryProvider::FixedWorld;
    bool const yield_detail = demand.camera.yield_detail(readers.pressure);
    if (demand.provider == GeometryProvider::Virtualized &&
        select_instances(world, camera, width, height, yield_detail ? 0U : options.mesh_page_budget_kib, result)) {
        resolve_cuts();
        entries_.clear();
        pages_ = {};
        return result;
    }
    instance_sources_.clear();
    if (fixed) {
        pages_ = {};
    } else if (interactive && resources_ && demand.provider == GeometryProvider::FixedPages && width && height &&
               exact_sources_fit(world, options, *resources_)) {
        pages_ = {};
        status.paging.fully_resident = true;
    } else {
        pages_.select(world, camera, width, height, options, result, resources_, turn_radians, interactive, yield_detail, readers.feedback);
    }
    // Deduplicate work on the owner thread. Builders touch only immutable
    // sources and separate cache entries. Keep selection and budgets ordered.
    struct Cook {
        Entry*                                   destination;
        std::shared_ptr<assets::MeshAsset const> source;
    };
    std::vector<Cook>        cooks;
    std::vector<std::size_t> candidates;
    candidates.reserve(world.sections.size());
    scene::EvaluatedStaticMeshSection proxy;
    for (std::size_t index = 0; index < world.sections.size(); ++index) {
        auto const& section = world.sections[index];
        if (result.choices[index].mesh)
            continue;
        auto* routing =
            resources_ && (options.gpu_geometry || demand.provider == GeometryProvider::FixedPages) ? &status.paging.routing : nullptr;
        if (!mesh_lod_candidate(section, routing)) {
            continue;
        }
        ++status.eligible_sections;
        status.source_triangles += section.mesh->indices.size() / 3;
        // Paged views keep sub-page meshes exact even if a ray consumer
        // prevents a GPU cut. Standalone and fixed world LOD remain separate.
        if (!fixed && options.mesh_page_budget_kib && section.mesh->indices.size() < 3U * page_min_triangles) {
            ++status.paging.routing.small_meshes;
            result.choices[index].mesh = section.mesh;
            status.rendered_triangles += section.mesh->indices.size() / 3;
            continue;
        }
        // The interactive source set fits outright. It bypassed page
        // selection, so count each exact placement here without recovery.
        if (routing && status.paging.fully_resident)
            ++routing->no_reduction;
        auto& entry = entries_[section.mesh.get()];
        candidates.push_back(index);
        if (!entry.seen && !entry.generated && !status.paging.fully_resident && (fixed || options.static_mesh_lod_error_pixels > 0))
            cooks.push_back({&entry, section.mesh});
        entry.seen = true;
    }
    if (!cooks.empty()) {
        TAJS_PROFILE_SCOPE_CATEGORY("Renderer.BuildMeshLods", diagnostics::Category::Scene);
        std::atomic_size_t next{};
        core::parallel_invoke(static_cast<unsigned>(std::min<std::size_t>(6, cooks.size())), [&] {
            for (;;) {
                auto i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= cooks.size())
                    return;
                auto const& cook = cooks[i];
                cook.destination->lods = assets::build_static_mesh_lods(cook.source);
                cook.destination->generated = true;
            }
        });
    }
    for (auto index : candidates) {
        auto const& section = world.sections[index];
        auto&       entry = entries_.at(section.mesh.get());
        if (entry.lods.levels.empty())
            entry.lods.levels.push_back({section.mesh, 0.F});
        auto const& levels = entry.lods.levels;
        auto&       choice = result.choices[index];
        if (fixed && levels.size() > 1) {
            // Frobenius norm conservatively covers nonuniform scale and shear.
            double const scale = geometry_transform_scale(DirectX::XMLoadFloat4x4(&section.transform));
            for (unsigned level = 1; level < levels.size(); ++level) {
                double const error = scale * levels[level].error_m;
                if (!std::isfinite(error) || error > demand.camera.error_m)
                    break;
                choice.level = level;
            }
            if (choice.level) {
                ++status.coarsened_sections;
                status.maximum_error_m = std::max(status.maximum_error_m, scale * levels[choice.level].error_m);
            }
        } else if (levels.size() > 1 && !status.paging.fully_resident && options.static_mesh_lod_error_pixels > 0) {
            proxy.transform = section.transform;
            proxy.bounds = turn_bounds(section.bounds, camera, turn_radians, turn_radians > 0 ? MeshLodWindow::translation_m : 0.F);
            bool const   radial = interactive && demand.rays.quality == GeometryQuality::MatchedCamera && !options.mesh_page_budget_kib;
            double const scale = radial ? 1. : mesh_projected_error(proxy, camera, width, height, 1.F, turn_radians);
            auto const   projected = [&](float e) { return radial ? radial_error(section, camera, width, height, e) : scale * e; };
            bool const   known = index < previous.size() && previous[index].source == choice.source && previous[index].key == choice.key;
            for (unsigned level = 1; std::isfinite(scale) && level < levels.size(); ++level) {
                // Require room to spare before coarsening. Refinement is
                // immediate when the requested budget would be exceeded.
                double const fraction = known && previous[index].level < level ? .85 : 1.;
                if (projected(levels[level].error_m) > demand.camera.error_pixels * fraction) {
                    break;
                }
                choice.level = level;
            }
            if (choice.level != 0) {
                ++status.coarsened_sections;
                status.maximum_error_pixels = std::max(status.maximum_error_pixels, projected(levels[choice.level].error_m));
            }
        }
        choice.mesh = levels[choice.level].mesh;
        if (uses_mesh_clusters(options) && assets::static_mesh_candidate(*choice.mesh)) {
            entry.clusters.resize(levels.size());
            auto& clustered = entry.clusters[choice.level];
            if (!clustered) {
                auto order = choice.level == 0 ? std::make_shared<std::vector<unsigned>>() : nullptr;
                clustered = std::make_shared<assets::ClusteredMesh const>(assets::build_mesh_clusters(choice.mesh, order.get()));
                if (order) {
                    entry.source_triangles = std::move(order);
                }
            }
            if (choice.level == 0) {
                choice.source_triangles = entry.source_triangles;
            }
            choice.clusters = clustered;
            choice.mesh = clustered->mesh;
            status.cluster_instances += clustered->clusters.size();
        }
        status.rendered_triangles += choice.mesh->indices.size() / 3;
    }
    std::erase_if(entries_, [](auto const& pair) { return !pair.second.seen; });
    for (auto& pair : entries_) {
        auto& entry = pair.second;
        for (auto const& level : std::span(entry.lods.levels).subspan(1)) {
            status.derived_bytes += assets::mesh_geometry_bytes(*level.mesh);
        }
        if (!uses_mesh_clusters(options)) {
            entry.clusters.clear();
            entry.source_triangles.reset();
        }
        if (entry.source_triangles) {
            status.derived_bytes += entry.source_triangles->size() * sizeof(unsigned);
        }
        for (auto const& clustered : entry.clusters) {
            if (clustered) {
                status.derived_bytes +=
                    assets::mesh_geometry_bytes(*clustered->mesh) + clustered->clusters.size() * sizeof(assets::MeshCluster);
            }
        }
    }
    resolve_cuts();
    return result;
}

void MeshChoice::apply_row(scene::EvaluatedStaticMeshSection& row, std::size_t index) const {
    if (cuts) {
        bool const use_source = !cuts->uses(GeometryCut::Selected) || (retains_source() && index == 0);
        row.readers = cuts->membership(use_source ? GeometryCut::Source : GeometryCut::Selected);
        if (use_source) {
            if (terrain)
                row.mesh = terrain->levels.at(0).mesh;
            return;
        }
        if (retains_source()) {
            --index;
            row.mesh_page = 1;
        }
    }
    if (!mesh)
        return;
    if (pages) {
        row.mesh_page = static_cast<unsigned>(index + 1);
        pages->at(index)->apply_to(row);
    } else {
        row.mesh = mesh;
        row.static_mesh_lod = level;
        row.mesh_clusters = clusters;
        row.source_triangles = source_triangles;
    }
}

void apply_mesh_lods(scene::RenderWorldSnapshot& world, std::span<MeshChoice const> choices) {
    if (choices.empty()) {
        return;
    }
    if (choices.size() != world.sections.size()) {
        throw std::invalid_argument("Mesh LOD selections must match their publication.");
    }
    std::size_t rows = choices.size();
    // Validate the entire publication before moving any section. Terrain
    // selects its physical mesh separately within the same chunk.
    for (std::size_t index = 0; index < choices.size(); ++index) {
        auto const& choice = choices[index];
        auto const& section = world.sections[index];
        if (choice.cuts && (choice.cuts->eligible != section.membership() ||
                            (section.terrain_lods && section.terrain_lods->levels.at(choice.level).mesh != section.mesh)))
            throw std::invalid_argument("Geometry reader eligibility or terrain cut changed before publication.");
        if (choice.key != section.surface_key() || choice.terrain != section.terrain_lods.get() ||
            (!choice.terrain && choice.source != section.mesh.get()) || (choice.mesh && requires_exact_surface(section)))
            throw std::invalid_argument("Mesh LOD selection belongs to a different section.");
        rows += choice.row_count() - 1;
    }
    std::vector<scene::EvaluatedStaticMeshSection> expanded;
    bool const paging = rows != choices.size() || std::ranges::any_of(choices, [](auto const& choice) { return choice.pages != nullptr; });
    if (paging) {
        expanded.reserve(rows);
    }
    for (std::size_t index = 0; index < choices.size(); ++index) {
        auto const& choice = choices[index];
        auto&       section = world.sections[index];
        if (!paging) {
            choice.apply_row(section, 0);
            continue;
        }
        auto const count = choice.row_count();
        for (std::size_t i = 0; i < count; ++i) {
            auto& target = i + 1 == count ? expanded.emplace_back(std::move(section)) : expanded.emplace_back(section);
            choice.apply_row(target, i);
        }
    }
    if (paging)
        world.sections = std::move(expanded);
}
} // namespace tajs::renderer
