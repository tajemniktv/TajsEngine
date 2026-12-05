#include "engine/assets/native_import.h"

#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"
#include "engine/scene/material_edit.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {

std::string utf8_stem(const std::filesystem::path &path) {
    const auto text = path.stem().u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}

std::string clean_import_name(std::string name) {
    for (auto &character : name) {
        if (static_cast<unsigned char>(character) < 32 || std::string_view(R"(<>:"/\|?*)").contains(character)) character = '_';
    }
    return name.empty() ? "Imported" : name;
}

AssetId store(AssetDatabase &database, const std::filesystem::path &source, std::string key,
              std::string name, const std::filesystem::path &folder, AssetPayload payload, bool refresh) {
    if (const auto *record = database.find(source, key)) {
        const auto id = record->id;
        if (refresh) database.replace(id, std::move(payload));
        return id;
    }
    name = clean_import_name(std::move(name));
    std::string candidate = name;
    for (unsigned suffix = 2; std::ranges::any_of(database.records(), [&](const auto &entry) {
             return entry.folder == folder && entry.name == candidate;
         }); ++suffix) {
        candidate = name + " " + std::to_string(suffix);
    }
    return database.create(std::move(candidate), std::move(payload), folder, source, std::move(key));
}

AssetId import_image(AssetDatabase &database, const std::filesystem::path &source, std::string key,
                     std::string name, Texture2DAsset texture, bool refresh) {
    if (const auto *record = database.find(source, key)) {
        if (const auto *previous = record->get<Texture2DAsset>()) {
            texture.color_space = previous->color_space;
            texture.compression = previous->compression;
            texture.generate_mips = previous->generate_mips;
        }
    }
    return store(database, source, std::move(key), std::move(name), L"Textures", std::move(texture), refresh);
}

std::vector<std::uint8_t> read_texture_bytes(const std::filesystem::path &source) {
    constexpr std::uint64_t maximum = 256ull * 1024 * 1024;
    std::ifstream file(source, std::ios::binary | std::ios::ate);
    const auto length = file.tellg();
    if (length <= 0 || static_cast<std::uint64_t>(length) > maximum) {
        throw std::runtime_error("Texture source must be readable and within the 256 MiB import limit.");
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Could not read the entire texture source.");
    }
    return bytes;
}

} // namespace

std::vector<AssetId> import_gltf_assets(AssetDatabase &database, const std::filesystem::path &input,
                                       const GltfAsset &gltf, bool reimport) {
    auto staged = database;
    const auto source = std::filesystem::weakly_canonical(std::filesystem::absolute(input));
    std::unordered_map<const ImageAsset *, AssetId> images;
    for (const auto &image : gltf.images) {
        const auto id = import_image(staged, source, "texture:" + image.key, image.name, Texture2DAsset{image.image}, reimport);
        images.emplace(image.image.get(), id);
    }
    const auto default_material = [&](std::size_t index) {
        const auto &identity = gltf.material_sources.at(index);
        const auto key = "material:" + identity.key;
        if (const auto *record = staged.find(source, key)) return record->id;
        if (!identity.surface) throw std::invalid_argument("The imported primitive is missing its material data.");
        MaterialAsset material{.surface = *identity.surface, .textures = {}};
        for (std::size_t slot = 0; slot < material.textures.size(); ++slot) {
            const auto property = static_cast<scene::MaterialProperty>(static_cast<unsigned>(scene::MaterialProperty::BaseColorTexture) + slot);
            const auto &binding = scene::material_texture(material.surface, property);
            if (binding.image) {
                material.textures[slot] = {images.at(binding.image.get()), binding.texcoord, binding.address_u, binding.address_v};
                scene::material_detail::set_texture_binding(material.surface, property, {});
            }
        }
        return store(staged, source, key, identity.name, L"Materials", std::move(material), false);
    };

    std::vector<AssetId> imported(gltf.mesh_sources.size());
    for (std::size_t i = 0; i < imported.size(); ++i) {
        const auto &entry = gltf.mesh_sources[i];
        if (entry.primitives.empty()) continue;
        const auto source_key = "mesh:" + entry.key;
        const auto *previous = staged.find(source, source_key);
        if (previous && !reimport) {
            imported[i] = previous->id;
            continue;
        }
        // Retain the old payload while dependent material insertion can grow the registry.
        const auto old_payload = previous ? previous->payload_data() : nullptr;
        const auto *old_mesh = old_payload ? std::get_if<StaticMeshAsset>(old_payload.get()) : nullptr;
        // Reimport replaces source geometry while retaining native slot edits and collision policy.
        auto mesh = old_mesh ? *old_mesh : StaticMeshAsset{};
        mesh.primitives.clear();
        mesh.primitives.reserve(entry.primitives.size());
        std::unordered_map<std::string_view, unsigned> slots;
        for (const auto index : entry.primitives) {
            const auto &identity = gltf.material_sources.at(index);
            const auto [slot, inserted] = slots.try_emplace(identity.key, static_cast<unsigned>(mesh.slots.size()));
            if (inserted) {
                auto name = clean_import_name(identity.name);
                auto old = std::ranges::find(mesh.slots, identity.key, &MaterialSlot::source_key);
                if (old == mesh.slots.end()) {
                    old = std::ranges::find_if(mesh.slots, [&](const auto &candidate) {
                        return candidate.source_key.empty() && candidate.name == name;
                    });
                }
                if (old != mesh.slots.end()) {
                    slot->second = static_cast<unsigned>(old - mesh.slots.begin());
                    if (old->id.empty()) old->id = old->name;
                    old->source_key = identity.key;
                } else {
                    const auto base_name = name;
                    for (unsigned suffix = 2; std::ranges::find(mesh.slots, name, &MaterialSlot::name) != mesh.slots.end(); ++suffix) {
                        name = base_name + " " + std::to_string(suffix);
                    }
                    mesh.slots.push_back({std::move(name), default_material(index), asset_id_string(new_asset_id()), identity.key});
                }
            }
            mesh.primitives.push_back({gltf.meshes.at(index), slot->second});
        }
        imported[i] = store(staged, source, source_key, entry.name, L"Meshes", std::move(mesh), reimport);
    }
    staged.validate();
    database = std::move(staged);
    return imported;
}

AssetId import_gltf_composition(AssetDatabase &database, const std::filesystem::path &input,
                           const GltfAsset &gltf, bool reimport) {
    auto staged = database;
    const auto source = std::filesystem::weakly_canonical(std::filesystem::absolute(input));
    const auto meshes = import_gltf_assets(staged, source, gltf, reimport);
    scene::LevelDocument definition;
    scene::SceneObject root;
    root.name = clean_import_name(utf8_stem(source));
    root.id = scene::allocate_entity_id(definition);
    const auto root_id = root.id;
    definition.objects.push_back(std::move(root));
    definition.objects.reserve(gltf.nodes.size() + 1);
    std::vector<scene::EntityId> ids;
    ids.reserve(gltf.nodes.size());
    for (const auto &node : gltf.nodes) {
        const auto parent = node.parent ? ids.at(*node.parent) : root_id;
        if (node.mesh) {
            ids.push_back(scene::place_mesh(definition, meshes.at(*node.mesh), clean_import_name(node.name)));
        } else {
            scene::SceneObject group;
            group.id = scene::allocate_entity_id(definition);
            group.name = clean_import_name(node.name);
            group.parent = parent;
            ids.push_back(group.id);
            definition.objects.push_back(std::move(group));
        }
        auto &entity = definition.objects.back();
        entity.parent = parent;
        entity.local_basis = node.transform;
        entity.position = {node.transform._41, node.transform._42, node.transform._43};
        entity.local_basis._41 = entity.local_basis._42 = entity.local_basis._43 = 0;
    }
    auto composition = scene::capture_composition(definition, root_id);
    const auto result = store(staged, source, "prefab", utf8_stem(source), L"Blueprints", std::move(composition), reimport);
    database = std::move(staged);
    return result;
}

AssetPayload read_texture_source(const std::filesystem::path &source, AssetKind kind) {
    auto bytes = read_texture_bytes(source);
    if (kind == AssetKind::EnvironmentTexture) {
        static_cast<void>(platform::decode_radiance_hdr(bytes));
        return EnvironmentTextureAsset{std::move(bytes)};
    }
    if (kind != AssetKind::Texture2D) throw std::invalid_argument("Expected a texture asset kind.");
    static_cast<void>(platform::decode_texture_image(bytes, 1));
    return Texture2DAsset{std::make_shared<const ImageAsset>(ImageAsset{std::move(bytes)})};
}

AssetId import_texture_asset(AssetDatabase &database, const std::filesystem::path &input, AssetPayload payload, bool reimport) {
    const auto source = std::filesystem::weakly_canonical(std::filesystem::absolute(input));
    auto name = utf8_stem(source);
    if (auto *texture = std::get_if<Texture2DAsset>(&payload)) {
        return import_image(database, source, "texture", std::move(name), std::move(*texture), reimport);
    }
    if (!std::holds_alternative<EnvironmentTextureAsset>(payload)) throw std::invalid_argument("Expected a texture payload.");
    return store(database, source, "environment", std::move(name), L"Environments", std::move(payload), reimport);
}

} // namespace tajs::assets
