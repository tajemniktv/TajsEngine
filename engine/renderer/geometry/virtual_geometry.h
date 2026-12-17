#pragma once

#include "engine/assets/mesh_detail.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::renderer {
// The prefix before the first replacement contains one complete surface,
// including any coarse terminals forced by missing fine data.
inline unsigned terminal_indices(assets::ClusteredMesh const* mesh, unsigned full_count) {
    if (mesh) {
        if (mesh->ancestor_count)
            full_count = std::min(full_count, mesh->clusters.at(mesh->clusters.size() - mesh->ancestor_count).first_index);
        for (auto const& group : mesh->clusters)
            if (group.parent != ~0U)
                full_count = std::min(full_count, mesh->clusters.at(group.parent).first_index);
    }
    return full_count;
}

// A publication retains its cooked group IDs even if residency changes the
// local command order. All terminal groups precede the coarser alternatives
// so a single conventional draw can cover the entire resident surface.
struct ResidentGeometry {
    assets::ClusteredMesh draws;
    std::vector<unsigned> cooked_groups;
    std::vector<unsigned> source_triangles;
};

inline ResidentGeometry resident_geometry(assets::VirtualGeometry const& geometry, float pixels_per_unit, float error_pixels,
                                          std::span<unsigned char const> resident = {}) {
    auto const& groups = geometry.groups;
    if (!geometry.mesh || groups.empty() || !assets::conservative_geometry_groups(groups) ||
        (!resident.empty() && resident.size() != groups.size()) || !std::isfinite(pixels_per_unit) || pixels_per_unit <= 0 ||
        !std::isfinite(error_pixels) || error_pixels < 0)
        throw std::invalid_argument("Invalid resident hierarchy.");
    std::vector<bool> terminal(groups.size(), true), missing(groups.size()), omitted(groups.size());
    for (unsigned i = 0; i < groups.size(); ++i) {
        auto const parent = groups[i].parent;
        bool const absent = !resident.empty() && !resident[i];
        if (parent == ~0U) {
            if (absent)
                throw std::invalid_argument("Missing resident root.");
            continue;
        }
        if (parent <= i || parent >= groups.size())
            throw std::invalid_argument("Invalid replacement order.");
        terminal[parent] = false;
        if (absent)
            missing[parent] = true;
    }
    for (auto i = groups.size(); i-- > 0;) {
        auto const parent = groups[i].parent;
        terminal[i] = terminal[i] || missing[i];
        omitted[i] = parent != ~0U && (omitted[parent] || terminal[parent]);
    }
    ResidentGeometry      result;
    std::vector<unsigned> remap(groups.size(), ~0U);
    for (bool leaves : {true, false}) {
        for (unsigned i = 0; i < groups.size(); ++i) {
            if (omitted[i] || terminal[i] != leaves)
                continue;
            remap[i] = static_cast<unsigned>(result.cooked_groups.size());
            result.cooked_groups.push_back(i);
        }
    }
    auto const&                        source = *geometry.mesh;
    std::shared_ptr<assets::MeshAsset> packed;
    std::vector<unsigned>              vertices;
    if (result.cooked_groups.size() != groups.size()) {
        packed = std::make_shared<assets::MeshAsset>();
        packed->min = source.min;
        packed->max = source.max;
        packed->texcoord_mask = source.texcoord_mask;
        packed->tangent_texcoord = source.tangent_texcoord;
        packed->shading = source.shading;
        packed->source_mesh_name = source.source_mesh_name;
        packed->source_primitive_index = source.source_primitive_index;
        packed->source_name_unique = source.source_name_unique;
        vertices.resize(source.vertices.size(), ~0U);
    }
    for (auto i : result.cooked_groups) {
        auto const& g = groups[i];
        auto const  first = packed ? static_cast<unsigned>(packed->indices.size()) : g.first_index;
        if (packed) {
            for (unsigned k = 0; k < g.index_count; ++k) {
                auto const vertex = source.indices.at(g.first_index + k);
                auto&      local = vertices.at(vertex);
                if (local == ~0U) {
                    local = static_cast<unsigned>(packed->vertices.size());
                    packed->vertices.push_back(source.vertices.at(vertex));
                }
                packed->indices.push_back(local);
            }
        }
        auto const faces = std::span(geometry.source_triangles).subspan(g.first_index / 3, g.index_count / 3);
        result.source_triangles.insert(result.source_triangles.end(), faces.begin(), faces.end());
        auto const threshold = terminal[i]         ? 0.F
                               : error_pixels == 0 ? std::numeric_limits<float>::max()
                                                   : g.error_m * pixels_per_unit / error_pixels;
        result.draws.clusters.push_back({g.min, g.max, first, g.index_count, 0, g.parent == ~0U ? ~0U : remap[g.parent], threshold});
    }
    result.draws.mesh = packed ? packed : geometry.mesh;
    return result;
}
} // namespace tajs::renderer
