#include "engine/scene/project_assets.h"

#include "engine/assets/gltf.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <format>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tajs::scene {
namespace {

bool same_source(const std::filesystem::path &left, const std::filesystem::path &right) {
    if (left.lexically_normal() == right.lexically_normal()) {
        return true;
    }
    std::error_code error;
    return std::filesystem::equivalent(left, right, error);
}

template <typename T>
void inherit(T &value, const T &previous, const T &next) {
    if (value == previous) {
        value = next;
    }
}

void inherit(DirectX::XMFLOAT3 &value, const DirectX::XMFLOAT3 &previous, const DirectX::XMFLOAT3 &next) {
    if (value.x == previous.x && value.y == previous.y && value.z == previous.z) {
        value = next;
    }
}

assets::SurfaceMaterial refreshed_material(assets::SurfaceMaterial material,
                                           const assets::SurfaceMaterial &previous,
                                           const assets::SurfaceMaterial &next) {
    inherit(material.base_color, previous.base_color, next.base_color);
    inherit(material.emission, previous.emission, next.emission);
    inherit(material.roughness, previous.roughness, next.roughness);
    inherit(material.metallic, previous.metallic, next.metallic);
    inherit(material.opacity, previous.opacity, next.opacity);
    inherit(material.alpha_cutoff, previous.alpha_cutoff, next.alpha_cutoff);
    inherit(material.normal_scale, previous.normal_scale, next.normal_scale);
    inherit(material.occlusion_strength, previous.occlusion_strength, next.occlusion_strength);
    inherit(material.double_sided, previous.double_sided, next.double_sided);
    inherit(material.base_color_texture, previous.base_color_texture, next.base_color_texture);
    inherit(material.metallic_roughness_texture, previous.metallic_roughness_texture, next.metallic_roughness_texture);
    inherit(material.normal_texture, previous.normal_texture, next.normal_texture);
    inherit(material.occlusion_texture, previous.occlusion_texture, next.occlusion_texture);
    inherit(material.emissive_texture, previous.emissive_texture, next.emissive_texture);
    return material;
}

} // namespace

std::filesystem::path canonical_asset_source(const std::filesystem::path &source) {
    if (!is_gltf(source)) {
        throw std::invalid_argument("Project mesh assets must use .gltf or .glb.");
    }
    return std::filesystem::weakly_canonical(std::filesystem::absolute(source));
}

AssetId register_project_asset(Project &project, const std::filesystem::path &source) {
    auto path = canonical_asset_source(source);
    const auto existing = std::ranges::find_if(project.assets, [&](const ProjectAsset &asset) {
        return same_source(asset.source, path);
    });
    if (existing != project.assets.end()) {
        return existing->id;
    }
    if (project.next_asset_id == 0 || project.next_asset_id == std::numeric_limits<AssetId>::max()) {
        throw std::overflow_error("The project has exhausted its asset IDs.");
    }
    const auto id = project.next_asset_id;
    project.assets.push_back({id, std::move(path)});
    ++project.next_asset_id;
    return id;
}

void validate_project_assets(const Project &project) {
    if (project.next_asset_id == 0) {
        throw std::runtime_error("The next asset ID must be positive.");
    }
    std::unordered_set<AssetId> ids;
    std::unordered_set<std::filesystem::path> sources;
    for (const auto &asset : project.assets) {
        if (asset.id == 0 || asset.id >= project.next_asset_id || !ids.insert(asset.id).second) {
            throw std::runtime_error("Project asset IDs must be distinct, positive, and below the next asset ID.");
        }
        if (!is_gltf(asset.source)) {
            throw std::runtime_error("Project mesh assets must use .gltf or .glb.");
        }
        if (!sources.insert(std::filesystem::absolute(asset.source).lexically_normal()).second) {
            throw std::runtime_error("The project lists this asset source twice.");
        }
    }
}

std::size_t reimport_mesh_asset(SceneDocument &document, const std::filesystem::path &source,
                                const assets::GltfAsset &imported) {
    const auto path = canonical_asset_source(source);
    std::unordered_map<std::string_view, std::unordered_map<std::size_t, std::size_t>> named_primitives;
    for (std::size_t index = 0; index < imported.meshes.size(); ++index) {
        if (const auto &primitive = imported.meshes[index]; primitive && primitive->source_name_unique) {
            named_primitives[primitive->source_mesh_name].emplace(primitive->source_primitive_index, index);
        }
    }

    struct Replacement {
        std::size_t object;
        std::size_t mesh;
        assets::SurfaceMaterial material;
    };
    std::vector<Replacement> replacements;
    std::unordered_map<std::filesystem::path, bool> matching_sources;
    for (std::size_t index = 0; index < document.objects.size(); ++index) {
        const auto &object = document.objects[index];
        if (object.shape != Shape::Mesh || !object.mesh) {
            continue;
        }
        auto [match, inserted] = matching_sources.try_emplace(object.mesh_source, false);
        if (inserted) {
            match->second = same_source(object.mesh_source, path);
        }
        if (!match->second) {
            continue;
        }
        const auto &previous = *object.mesh;
        auto slot = object.mesh_index;
        if (previous.source_name_unique) {
            slot = imported.meshes.size();
            const auto named = named_primitives.find(previous.source_mesh_name);
            if (named != named_primitives.end()) {
                const auto primitive = named->second.find(previous.source_primitive_index);
                if (primitive != named->second.end()) {
                    slot = primitive->second;
                }
            }
        }
        if (slot >= imported.meshes.size() || !imported.meshes[slot] ||
            imported.meshes[slot]->source_mesh_name != previous.source_mesh_name ||
            imported.meshes[slot]->source_primitive_index != previous.source_primitive_index) {
            throw std::runtime_error(std::format("Reimport could not match mesh {} used by entity {}.",
                                                 object.mesh_index, object.id));
        }
        replacements.push_back({index, slot, refreshed_material(object.material, previous.material,
                                                               imported.meshes[slot]->material)});
    }

    for (auto &replacement : replacements) {
        auto &object = document.objects[replacement.object];
        object.mesh_index = replacement.mesh;
        object.mesh = imported.meshes[replacement.mesh];
        object.material = std::move(replacement.material);
    }
    return replacements.size();
}

} // namespace tajs::scene
