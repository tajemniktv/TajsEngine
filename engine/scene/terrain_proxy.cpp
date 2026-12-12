#include "engine/scene/terrain_proxy.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::scene {
std::size_t TerrainProxySource::bytes() const { return vertices * sizeof(assets::MeshVertex) + indices * sizeof(std::uint32_t); }

TerrainProxyIndex index_terrain_proxies(WorldCellIndex const& cells, std::span<EvaluatedStaticMeshSection const> sections) {
    TerrainProxyIndex result;
    for (auto const& cell : cells.cells) {
        result.emplace(cell.id, TerrainProxySource{.bounds = cell.bounds});
    }
    for (std::size_t i = 0; i < sections.size(); ++i) {
        auto const& section = sections[i];
        auto const  it = result.find(section.id);
        if (it == result.end()) {
            continue;
        }
        if (!section.terrain_lods || section.terrain_lods->levels.empty()) {
            // A deformed or otherwise substituted primitive invalidates the region.
            result.erase(it);
            continue;
        }
        auto const& coarse = section.terrain_lods->levels.back();
        auto&       source = it->second;
        source.sections.push_back(i);
        source.vertices += coarse.mesh->vertices.size();
        source.indices += coarse.mesh->indices.size();
        source.maximum_error_m = std::max(source.maximum_error_m, coarse.maximum_error_m);
    }
    for (auto const& cell : cells.cells) {
        if (auto const it = result.find(cell.id); it != result.end()) {
            auto const& source = it->second;
            if (source.indices == 0 || source.bytes() >= cell.terrain_bytes ||
                source.vertices > std::numeric_limits<std::uint32_t>::max() || source.indices > std::numeric_limits<std::uint32_t>::max()) {
                result.erase(it);
            }
        }
    }
    return result;
}

EvaluatedStaticMeshSection build_terrain_proxy(TerrainProxySource const& source, std::span<EvaluatedStaticMeshSection const> sections) {
    using namespace DirectX;
    if (source.sections.empty() || source.sections.front() >= sections.size()) {
        throw std::invalid_argument("A terrain proxy needs indexed terrain sections.");
    }
    auto result = sections[source.sections.front()];
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices.reserve(source.vertices);
    mesh->indices.reserve(source.indices);
    mesh->texcoord_mask = result.mesh->texcoord_mask;
    mesh->tangent_texcoord = result.mesh->tangent_texcoord;
    mesh->min = result.mesh->min;
    mesh->max = result.mesh->max;
    for (auto index : source.sections) {
        if (index >= sections.size() || sections[index].id != result.id || !sections[index].terrain_lods ||
            sections[index].terrain_lods->levels.empty()) {
            throw std::invalid_argument("Terrain proxy sources must belong to one region.");
        }
        auto const& section = sections[index];
        auto const& chunk = *section.terrain_lods->levels.back().mesh;
        auto const  base = static_cast<std::uint32_t>(mesh->vertices.size());
        mesh->vertices.insert(mesh->vertices.end(), chunk.vertices.begin(), chunk.vertices.end());
        for (auto vertex : chunk.indices) {
            mesh->indices.push_back(base + vertex);
        }
        XMStoreFloat3(&mesh->min, XMVectorMin(XMLoadFloat3(&mesh->min), XMLoadFloat3(&section.mesh->min)));
        XMStoreFloat3(&mesh->max, XMVectorMax(XMLoadFloat3(&mesh->max), XMLoadFloat3(&section.mesh->max)));
    }
    result.mesh = std::move(mesh);
    result.bounds = source.bounds;
    result.terrain_lods.reset();
    result.terrain_lod_error_pixels = 0;
    result.static_mesh_lod = 1;
    result.mesh_clusters.reset();
    return result;
}
} // namespace tajs::scene
