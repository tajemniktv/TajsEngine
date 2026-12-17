#include "engine/renderer/geometry/mesh_lod.h"

#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tajs::renderer {
bool needs_mesh_lods(FrameOptions const& options) {
    return options.output != Output::PathReference &&
           (options.static_mesh_lod_error_pixels > 0 || uses_mesh_clusters(options) || options.mesh_page_budget_kib > 0);
}

bool MeshLodWindow::covers(scene::Camera const& next, unsigned w, unsigned h, FrameOptions const& options) const {
    // The sum of Euler deltas bounds the total rotation angle.
    return gpu_geometry == options.gpu_geometry && (!gpu_geometry || mapped_shadows == maps_shadows(options.technique)) && width == w &&
           height == h && needs_mesh_lods(options) && options.static_mesh_lod_error_pixels == error_pixels &&
           options.mesh_page_budget_kib == budget_kib && uses_mesh_clusters(options) == clusters && camera.position.x == next.position.x &&
           camera.position.y == next.position.y && camera.position.z == next.position.z && camera.near_distance_m == next.near_distance_m &&
           camera.far_distance_m == next.far_distance_m && camera.projection_kind == next.projection_kind &&
           camera.vertical_fov_degrees == next.vertical_fov_degrees && camera.aspect_ratio == next.aspect_ratio &&
           camera.orthographic_width_m == next.orthographic_width_m && camera.orthographic_height_m == next.orthographic_height_m &&
           camera.reflected_y == next.reflected_y &&
           std::abs(camera.yaw - next.yaw) + std::abs(camera.pitch - next.pitch) + std::abs(camera.roll - next.roll) <= turn_radians;
}

bool mesh_lod_candidate(scene::EvaluatedStaticMeshSection const& section) {
    return section.mesh && !section.terrain_lods && section.static_mesh_lod == 0 && !section.material.hair &&
           !section.material.medium_interface && !section.material.null_interface && !section.material.alpha_blend &&
           section.material.transmission <= 0 && assets::static_mesh_candidate(*section.mesh);
}

MeshLodSelection MeshLodCache::select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width, unsigned height,
                                      FrameOptions const& options, std::span<MeshChoice const> previous, float turn_radians) {
    MeshLodSelection result;
    if (!needs_mesh_lods(options)) {
        entries_.clear();
        pages_ = {};
        return result;
    }
    for (auto& pair : entries_) {
        pair.second.seen = false;
    }
    auto& status = result.status;
    result.choices.resize(world.sections.size());
    pages_.select(world, camera, width, height, options, result, resources_, turn_radians);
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
