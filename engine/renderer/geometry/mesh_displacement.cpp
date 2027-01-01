#include "engine/renderer/geometry/mesh_displacement.h"

#include "engine/assets/mesh_detail.h"
#include "engine/assets/mesh_displacement.h"
#include "engine/scene/document.h"

#include <cmath>

namespace tajs::renderer {
std::size_t MeshDisplacementCache::Hash::operator()(Key const& key) const noexcept {
    auto       result = std::hash<assets::MeshAsset const*>{}(key.source.get());
    auto const combine = [&](std::size_t value) { result ^= value + 0x9e3779b9U + (result << 6U) + (result >> 2U); };
    combine(std::hash<assets::ImageAsset const*>{}(key.height.image.get()));
    combine(std::hash<float>{}(key.scale_m));
    combine(key.steps);
    combine(key.recessed);
    for (auto value : key.linear_transform) {
        combine(std::hash<float>{}(value));
    }
    return result;
}

std::shared_ptr<assets::MeshAsset const> MeshDisplacementCache::resolve(scene::EvaluatedStaticMeshSection const& section,
                                                                        Snapshot const&                          previous) {
    constexpr std::size_t budget = 64U * 1024U * 1024U;
    auto const&           material = section.material;
    if (!(material.displacement_steps > 0)) {
        return {};
    }
    ++status_.requested_sections;
    if (!section.mesh || section.terrain_lods || section.static_mesh_lod != 0 || !material.bump_texture.image || material.bump_scale == 0 ||
        material.medium_interface || material.null_interface || material.hair || material.displacement_steps > 6 ||
        std::floor(material.displacement_steps) != material.displacement_steps) {
        return {};
    }
    // Height is measured in world metres. Rotation, scale and shear can
    // affect local offsets, while translation leaves them unchanged.
    auto const& m = section.transform;
    Key         key{section.mesh,
                    material.bump_texture,
                    material.bump_scale,
                    static_cast<unsigned>(material.displacement_steps),
                    material.recessed_displacement,
                    {m._11, m._12, m._13, m._21, m._22, m._23, m._31, m._32, m._33}};
    auto const [entry, added] = entries_.try_emplace(key);
    auto& mesh = entry->second;
    if (added) {
        auto const remaining = budget - status_.derived_bytes;
        auto const old = previous ? previous->entries_.find(key) : entries_.end();
        if (previous && old != previous->entries_.end() && old->second) {
            if (assets::mesh_geometry_bytes(*old->second) <= remaining) {
                mesh = old->second;
            }
        } else {
            mesh = assets::build_displaced_mesh(*key.source, key.height, key.scale_m, key.steps, key.recessed, m, remaining);
        }
        if (mesh) {
            status_.derived_bytes += assets::mesh_geometry_bytes(*mesh);
        }
    }
    if (!mesh) {
        return {};
    }
    ++status_.displaced_sections;
    status_.source_triangles += section.mesh->indices.size() / 3;
    status_.displaced_triangles += mesh->indices.size() / 3;
    return mesh;
}

MeshDisplacementCache::Snapshot MeshDisplacementCache::evaluate(scene::RenderWorldSnapshot& world, Snapshot const& previous) {
    using namespace DirectX;
    std::shared_ptr<MeshDisplacementCache> active;
    for (auto& section : world.sections) {
        auto& material = section.material;
        if (!(material.displacement_steps > 0)) {
            continue;
        }
        if (!active) {
            active = std::make_shared<MeshDisplacementCache>();
        }
        auto const mesh = active->resolve(section, previous);
        if (!mesh) {
            continue;
        }
        auto const& m = section.transform;
        section.mesh = mesh;
        section.displaced = true;
        section.bounds = scene::mesh_bounds(*mesh, XMLoadFloat4x4(&m));
        XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&section.bounds.min)));
        XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&section.bounds.max)));
        // The displaced normal field already contains this height variation.
        material.bump_texture = {};
        material.displacement_steps = 0;
    }
    return active;
}
} // namespace tajs::renderer
