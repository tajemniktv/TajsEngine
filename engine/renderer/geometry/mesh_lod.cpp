#include "engine/renderer/geometry/mesh_lod.h"

#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/scene/document.h"
#include "engine/assets/virtual_geometry_product.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"

#include "engine/core/tasks.h"

#include <algorithm>
#include <chrono>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace tajs::renderer {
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

bool needs_mesh_lods(FrameOptions const& options) {
    return options.output != Output::PathReference &&
           (options.static_mesh_lod_error_pixels > 0 || uses_mesh_clusters(options) || options.mesh_page_budget_kib > 0);
}

bool MeshLodWindow::covers(scene::Camera const& next, unsigned w, unsigned h, FrameOptions const& options) const {
    // The sum of Euler deltas bounds the total rotation angle.
    return gpu_geometry == options.gpu_geometry && (!gpu_geometry || mapped_shadows == maps_shadows(options.technique)) && width == w &&
           height == h && needs_mesh_lods(options) && options.static_mesh_lod_error_pixels == error_pixels &&
           options.mesh_page_budget_kib == budget_kib && uses_mesh_clusters(options) == clusters &&
           (resident_instances ||
            (camera.position.x == next.position.x && camera.position.y == next.position.y && camera.position.z == next.position.z)) &&
           camera.near_distance_m == next.near_distance_m && camera.far_distance_m == next.far_distance_m &&
           camera.projection_kind == next.projection_kind && camera.vertical_fov_degrees == next.vertical_fov_degrees &&
           camera.aspect_ratio == next.aspect_ratio && camera.orthographic_width_m == next.orthographic_width_m &&
           camera.orthographic_height_m == next.orthographic_height_m && camera.reflected_y == next.reflected_y &&
           (resident_instances ||
            std::abs(camera.yaw - next.yaw) + std::abs(camera.pitch - next.pitch) + std::abs(camera.roll - next.roll) <= turn_radians);
}

bool mesh_lod_candidate(scene::EvaluatedStaticMeshSection const& section) {
    return section.mesh && !section.terrain_lods && section.static_mesh_lod == 0 && !section.material.hair &&
           !section.material.medium_interface && !section.material.null_interface && !section.material.alpha_blend &&
           section.material.transmission <= 0 && assets::static_mesh_candidate(*section.mesh);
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

struct MeshLodCache::InstanceCook {
    std::vector<std::weak_ptr<assets::MeshAsset const>> inputs;
    std::future<std::vector<InstanceSource>>            result;
    bool ready() const { return !result.valid() || result.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
};

bool MeshLodCache::cooks_ready() const { return instance_cook_ ? instance_cook_->ready() : pages_.cooks_ready(); }

// Repeated placements can exhaust the page-row budget even when their
// unique geometry fits easily. Collapse the forest into two complete cuts
// per source. Only alternative indices count against the detail budget.
// Overflow in the indirect layout always retains the exact prefix.
bool MeshLodCache::select_instances(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                                    FrameOptions const& options, MeshLodSelection& result, bool interactive) {
    if (!resources_ || !options.gpu_geometry || !options.mesh_page_budget_kib || !width || !height ||
        world.sections.size() <= mesh_page_row_limit || !resources_->device().optional_resources_enabled())
        return false;
    struct Placement {
        std::shared_ptr<assets::MeshAsset const> source;
        unsigned                                 count = 0;
        float                                    scale = 0;
        bool                                     opaque = false;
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
        placement.opaque |= !(row.material.alpha_cutoff > 0.F);
        ++placement.count;
        ++eligible;
    }
    if (eligible <= mesh_page_row_limit || eligible < order.size() * 4)
        return false;
    auto&       device = resources_->device();
    std::size_t remaining = std::min<std::size_t>(options.mesh_page_budget_kib * 1024ULL, base);
    auto const admission = graphics::plan_admission(device.video_memory_budget(), device.optional_growth_limit(), {2 * (base + remaining)});
    if (!admission.growth)
        return false;
    std::stable_sort(order.begin(), order.end(), [](auto const& a, auto const& b) { return a.count > b.count; });
    float const focal = geometry_focal_pixels(camera, width, height);
    float const target = options.static_mesh_lod_error_pixels > 0 ? options.static_mesh_lod_error_pixels : 1.F;
    auto const  cache = assets::derived_data_options();
    auto&       status = result.status;
    status.resident_instances = true;
    std::erase_if(instance_sources_, [&](auto const& item) { return !lookup.contains(item.first); });
    auto const cook = [cache](auto const& source) {
        InstanceSource entry;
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
            draws->clusters = {{source->min, source->max, 0, exact, 0, 1}, {source->min, source->max, exact, static_cast<unsigned>(count)}};
            draws->clusters.back().shadow_error_m = entry.error;
            entry.draws = std::move(draws);
        }

        return entry;
    };
    // Prepare the unique geometry in one bounded job. Publishing each
    // finished source separately would invalidate every placement table.
    if (!interactive)
        instance_cook_.reset();
    if (instance_cook_) {
        auto const& inputs = instance_cook_->inputs;
        if (std::ranges::any_of(inputs,
                                [&](auto const& input) {
                                    auto source = input.lock();
                                    return !source || !lookup.contains(source.get());
                                }) ||
            !instance_cook_->result.valid()) {
            instance_cook_.reset();
        } else if (instance_cook_->ready()) {
            for (auto& built : std::exchange(instance_cook_, {})->result.get()) {
                auto const key = built.source.get();
                instance_sources_.emplace(key, std::move(built));
            }
        }
    }
    if (interactive && instance_sources_.size() < order.size()) {
        status.paging.pending_sources = order.size() - instance_sources_.size();
        if (!instance_cook_) {
            auto job = std::make_shared<InstanceCook>();
            for (auto const& item : order)
                if (!instance_sources_.contains(item.source.get()))
                    job->inputs.emplace_back(item.source);
            std::packaged_task<std::vector<InstanceSource>()> task([weak = std::weak_ptr(job), inputs = job->inputs, cook] {
                std::vector<InstanceSource> output;
                for (auto const& input : inputs) {
                    auto source = input.lock();
                    if (!source || weak.expired())
                        break;
                    output.push_back(cook(source));
                }
                return output;
            });
            job->result = task.get_future();
            if (!core::try_schedule(core::Priority::Background, [task = std::move(task)]() mutable noexcept { task(); }))
                job->result = {};
            instance_cook_ = std::move(job);
        }
    }
    for (auto const& item : order) {
        auto const& source = item.source;
        if (interactive && !instance_sources_.contains(source.get()))
            continue;
        auto& entry = instance_sources_[source.get()];
        if (!entry.source)
            entry = cook(source);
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
    // budget and are shared across camera and shadow projections.
    for (auto const& item : order) {
        if (!instance_sources_.contains(item.source.get()))
            continue;
        auto& entry = instance_sources_.at(item.source.get());
        if (!entry.draws || lookup.at(item.source.get()) == SIZE_MAX)
            continue;
        auto const bytes = entry.draws->mesh->indices.size() * sizeof(unsigned);
        bool const eligible = item.opaque && item.count > 1 && bytes <= remaining;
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
        if (!mesh_lod_candidate(row))
            continue;
        ++status.eligible_sections;
        status.source_triangles += row.mesh->indices.size() / 3;
        auto const found = instance_sources_.find(row.mesh.get());
        if (found == instance_sources_.end())
            continue;
        auto const& entry = found->second;
        if (entry.draws && lookup.at(row.mesh.get()) != SIZE_MAX) {
            result.choices[i] = {row.mesh.get(), row.id, row.primitive, 0, entry.draws->mesh, entry.draws};
            status.cluster_instances += 2;
        }
    }
    status.rendered_triangles = status.source_triangles;
    return true;
}

MeshLodSelection MeshLodCache::select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                                      FrameOptions const& options, std::span<MeshChoice const> previous, float turn_radians,
                                      bool interactive) {
    MeshLodSelection result;
    if (!needs_mesh_lods(options)) {
        instance_cook_.reset();
        instance_sources_.clear();
        entries_.clear();
        pages_ = {};
        return result;
    }
    for (auto& pair : entries_) {
        pair.second.seen = false;
    }
    auto& status = result.status;
    result.choices.resize(world.sections.size());
    if (select_instances(world, camera, width, height, options, result, interactive)) {
        entries_.clear();
        pages_ = {};
        return result;
    }
    instance_cook_.reset();
    instance_sources_.clear();
    pages_.select(world, camera, width, height, options, result, resources_, turn_radians, interactive);
    bool const fixed_casters = options.gpu_geometry && maps_shadows(options.technique) &&
                               std::ranges::any_of(world.lights, [](auto const& light) { return light.properties.shadows; });
    if (fixed_casters) {
        for (std::size_t i = 0; i < result.choices.size(); ++i) {
            auto& choice = result.choices[i];
            choice.source_caster = choice.pages && world.sections[i].casts_shadows;
        }
    }
    scene::EvaluatedStaticMeshSection proxy;
    for (std::size_t index = 0; index < world.sections.size(); ++index) {
        auto const& section = world.sections[index];
        if (result.choices[index].mesh || !mesh_lod_candidate(section)) {
            continue;
        }
        ++status.eligible_sections;
        status.source_triangles += section.mesh->indices.size() / 3;
        auto& entry = entries_[section.mesh.get()];
        entry.seen = true;
        if (!entry.generated && options.static_mesh_lod_error_pixels > 0) {
            entry.lods = assets::build_static_mesh_lods(section.mesh);
            entry.generated = true;
        } else if (entry.lods.levels.empty()) {
            entry.lods.levels.push_back({section.mesh, 0.F});
        }
        auto const& levels = entry.lods.levels;
        auto&       choice = result.choices[index];
        choice.source = section.mesh.get();
        choice.id = section.id;
        choice.primitive = section.primitive;
        choice.source_caster = fixed_casters && section.casts_shadows && levels.size() > 1;
        if (levels.size() > 1 && options.static_mesh_lod_error_pixels > 0) {
            proxy.transform = section.transform;
            proxy.bounds = turn_bounds(section.bounds, camera, turn_radians);
            double const scale = mesh_projected_error(proxy, camera, width, height, 1.F, turn_radians);
            bool const   known = index < previous.size() && previous[index].source == choice.source && previous[index].id == choice.id &&
                                 previous[index].primitive == choice.primitive;
            for (unsigned level = 1; std::isfinite(scale) && level < levels.size(); ++level) {
                // Require room to spare before coarsening. Refinement is
                // immediate when the requested budget would be exceeded.
                double const fraction = known && previous[index].level < level ? .85 : 1.;
                if (scale * levels[level].error_m > options.static_mesh_lod_error_pixels * fraction) {
                    break;
                }
                choice.level = level;
            }
            if (choice.level != 0) {
                ++status.coarsened_sections;
                status.maximum_error_pixels = std::max(status.maximum_error_pixels, scale * levels[choice.level].error_m);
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
    return result;
}

void apply_mesh_lods(scene::RenderWorldSnapshot& world, std::span<MeshChoice const> choices) {
    if (choices.empty()) {
        return;
    }
    if (choices.size() != world.sections.size()) {
        throw std::invalid_argument("Mesh LOD selections must match their publication.");
    }
    std::size_t rows = choices.size();
    for (auto const& choice : choices) {
        rows += choice.source_caster;
        if (choice.pages) {
            rows += choice.pages->size() - 1;
        }
    }
    std::vector<scene::EvaluatedStaticMeshSection> expanded;
    bool const paging = rows != choices.size() || std::ranges::any_of(choices, [](auto const& choice) { return choice.pages != nullptr; });
    if (paging) {
        expanded.reserve(rows);
    }
    for (std::size_t index = 0; index < choices.size(); ++index) {
        auto const& choice = choices[index];
        auto&       section = world.sections[index];
        if (!choice.mesh) {
            if (paging)
                expanded.push_back(std::move(section));
            continue;
        }
        if (choice.source != section.mesh.get() || choice.id != section.id || choice.primitive != section.primitive) {
            throw std::invalid_argument("Mesh LOD selection belongs to a different section.");
        }
        if (choice.source_caster) {
            expanded.emplace_back(section).shadow_only = true;
            section.casts_shadows = false;
            section.mesh_page = 1;
        }
        if (choice.pages) {
            unsigned index_in_mesh = 0;
            for (auto const& page : *choice.pages) {
                auto& row = expanded.emplace_back(section);
                row.mesh = page->mesh;
                row.static_mesh_lod = page->level;
                row.mesh_clusters = page->clusters;
                row.mesh_page = ++index_in_mesh;
                row.source_triangles = page->source_triangles;
                row.bounds = scene::mesh_bounds(*row.mesh, DirectX::XMLoadFloat4x4(&row.transform));
            }
            continue;
        }
        section.mesh = choice.mesh;
        section.static_mesh_lod = choice.level;
        section.mesh_clusters = choice.clusters;
        section.source_triangles = choice.source_triangles;
        if (paging)
            expanded.push_back(std::move(section));
    }
    if (paging)
        world.sections = std::move(expanded);
}
} // namespace tajs::renderer
