#include "engine/scene/level_migration.h"

#include "engine/assets/native_import.h"
#include "engine/scene/components.h"
#include "engine/scene/material_edit.h"

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <format>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::scene {
namespace {

using namespace assets;
using DirectX::XMFLOAT3;
constexpr auto first_texture = static_cast<std::size_t>(MaterialProperty::BaseColorTexture);
constexpr auto surface_slot = "surface";
const std::filesystem::path material_folder = L"Materials";
const std::filesystem::path primitive_folder = L"Meshes/Primitives";

std::string asset_name(std::string_view suggested, std::string_view fallback) {
    std::string name(suggested);
    std::ranges::replace_if(name, [](unsigned char ch) {
        return ch < 32 || std::string_view("<>:\"/\\|?*").contains(static_cast<char>(ch));
    }, '_');
    const auto first = name.find_first_not_of(" .");
    if (first == name.npos) return std::string(fallback);
    return name.substr(first, name.find_last_not_of(" .") - first + 1);
}

std::string available_name(const AssetDatabase &database, const std::filesystem::path &folder, std::string name) {
    const auto exists = [&](const std::string &candidate) {
        const auto wide = std::filesystem::path(std::u8string(candidate.begin(), candidate.end())).native();
        return std::ranges::any_of(database.records(), [&](const auto &record) {
            if (record.folder != folder) return false;
            const auto cleaned = asset_name(record.name, "Asset");
            const auto other = std::filesystem::path(std::u8string(cleaned.begin(), cleaned.end())).native();
            return _wcsicmp(other.c_str(), wide.c_str()) == 0;
        });
    };
    const auto base = name;
    for (unsigned copy = 2; exists(name); ++copy) name = std::format("{} {}", base, copy);
    return name;
}

bool same_value(const MaterialValue &left, const MaterialValue &right) {
    return std::visit([&](const auto &value) {
        using Value = std::decay_t<decltype(value)>;
        const auto &other = std::get<Value>(right);
        if constexpr (std::is_same_v<Value, XMFLOAT3>) {
            return value.x == other.x && value.y == other.y && value.z == other.z;
        } else {
            return value == other;
        }
    }, left);
}

bool same_material(const MaterialAsset &left, const MaterialAsset &right) {
    if (left.textures != right.textures) return false;
    for (std::size_t index = 0; index < first_texture; ++index) {
        const auto property = static_cast<MaterialProperty>(index);
        if (!same_value(material_property_value(left.surface, property), material_property_value(right.surface, property))) {
            return false;
        }
    }
    return true;
}

AssetId material_asset(AssetDatabase &database, std::string name, MaterialAsset material) {
    for (const auto &record : database.records()) {
        if (const auto *candidate = record.get<MaterialAsset>(); candidate && same_material(*candidate, material)) return record.id;
    }
    return database.create(available_name(database, material_folder, std::move(name)), std::move(material), material_folder);
}

std::string filename_stem(const std::filesystem::path &path) {
    const auto stem = path.stem().u8string();
    return {stem.begin(), stem.end()};
}

AssetTextureBinding migrate_texture(AssetDatabase &database, const TextureBinding &binding,
                                  const std::filesystem::path &source, std::string_view name) {
    if (!binding.image) return {};
    AssetId id;
    for (const auto &record : database.records()) {
        const auto *texture = record.get<Texture2DAsset>();
        if (texture && texture->color_space == binding.color_space && texture->compression == binding.compression &&
            texture->generate_mips == binding.generate_mips &&
            (texture->image == binding.image || texture->image->encoded == binding.image->encoded)) {
            id = record.id;
            break;
        }
    }
    if (!id) {
        Texture2DAsset texture{binding.image, binding.color_space, binding.compression, binding.generate_mips};
        if (!source.empty() && !database.find(source, "texture")) {
            id = import_texture_asset(database, source, std::move(texture));
        } else {
            const auto folder = std::filesystem::path(L"Textures");
            const auto label = asset_name(source.empty() ? std::string(name) : filename_stem(source), "Texture");
            id = database.create(available_name(database, folder, label), std::move(texture), folder);
        }
    }
    return {id, binding.texcoord, binding.address_u, binding.address_v};
}

MaterialAsset migrate_material(AssetDatabase &database, const SurfaceMaterial &surface, std::string_view name,
                               const SceneObject *object = nullptr, bool overrides_only = false) {
    MaterialAsset result;
    result.surface = surface;
    for (std::size_t index = 0; index < result.textures.size(); ++index) {
        const auto property = static_cast<MaterialProperty>(first_texture + index);
        material_detail::set_texture_binding(result.surface, property, {});
        if (overrides_only && !object->material_overrides.test(first_texture + index)) continue;
        const auto &binding = material_texture(surface, property);
        const auto source = object ? material_texture_source(*object, property) : std::filesystem::path{};
        result.textures[index] = migrate_texture(database, binding, source,
            std::format("{} {}", name, material_property_metadata(property).name));
    }
    return result;
}

std::string material_label(const SceneObject &object) {
    return asset_name(object.name, "Mesh") + " Surface";
}

bool same_geometry(const MeshAsset &left, const MeshAsset &right) {
    static_assert(sizeof(MeshVertex) == sizeof(float) * 14);
    return left.vertices.size() == right.vertices.size() && left.indices == right.indices &&
           std::memcmp(left.vertices.data(), right.vertices.data(), left.vertices.size() * sizeof(MeshVertex)) == 0;
}

void migrate_primitive(SceneObject &object, AssetDatabase &database, PrimitiveKind kind) {
    const auto mesh = ensure_primitive_asset(database, kind);
    const auto label = material_label(object);
    const auto material = material_asset(database, label, migrate_material(database, object.material, label, &object));
    object.components.mesh_renderer = MeshRendererComponent{mesh, {{surface_slot, material}}};
    if (kind == PrimitiveKind::Column) object.size.z = object.size.x;
    object.shape = Shape::Mesh;
    object.material = {};
    object.material_overrides.reset();
    object.material_texture_sources = {};
}

void migrate_external_mesh(SceneObject &object, AssetDatabase &database) {
    if (!object.mesh || object.mesh_source.empty()) throw std::invalid_argument("A source-backed mesh needs geometry and a source path.");
    const auto source_key = std::format("legacy-primitive:{}", object.mesh_index);
    const auto *existing = database.find(object.mesh_source, source_key);
    AssetId mesh = existing ? existing->id : AssetId{};
    if (!mesh) {
        const auto label = asset_name(object.mesh->source_mesh_name, filename_stem(object.mesh_source));
        const auto surface = label + " Surface";
        const auto material = material_asset(database, surface, migrate_material(database, object.mesh->material, surface));
        auto geometry = std::make_shared<MeshAsset>(*object.mesh);
        geometry->material = {};
        const std::filesystem::path folder = L"Meshes";
        mesh = database.create(available_name(database, folder, label),
            StaticMeshAsset{{{std::move(geometry), 0}}, {{"Surface", material, surface_slot, {}}}},
            folder, object.mesh_source, source_key);
    }
    object.components.mesh_renderer = MeshRendererComponent{mesh, {}};
    object.mesh_source.clear();
    object.mesh_index = 0;
}

void migrate_mesh_overrides(SceneObject &object, AssetDatabase &database) {
    if (!object.material_overrides.any()) return;
    auto &component = *object.components.mesh_renderer;
    const auto *record = database.find(component.mesh);
    if (!record || !record->get<StaticMeshAsset>()) throw std::invalid_argument("A material override needs a native static mesh.");
    const auto slots = record->get<StaticMeshAsset>()->slots;
    const auto surface = material_label(object);
    const auto overrides = migrate_material(database, object.material, surface, &object, true);
    for (const auto &slot : slots) {
        const auto assignment = std::ranges::find(component.materials, slot.identifier(), &MaterialSlotOverride::slot);
        auto parent = assignment == component.materials.end() ? slot.material : assignment->material;
        if (!parent) parent = material_asset(database, "Default Surface", {});
        auto name = available_name(database, material_folder, asset_name(surface + " " + slot.name, "Surface Instance"));
        const auto id = database.create(std::move(name), MaterialInstanceAsset{parent, overrides, object.material_overrides}, material_folder);
        if (assignment == component.materials.end()) component.materials.push_back({slot.identifier(), id});
        else assignment->material = id;
    }
    object.material = {};
    object.material_overrides.reset();
    object.material_texture_sources = {};
}

SceneObject &append_group(SceneDocument &document, std::string name) {
    SceneObject object;
    object.shape = Shape::Group;
    object.id = allocate_entity_id(document);
    object.name = std::move(name);
    return document.objects.emplace_back(std::move(object));
}

void migrate_environment(Environment &environment, AssetDatabase &database) {
    if (environment.source.empty()) return;
    auto payload = read_texture_source(environment.source, AssetKind::EnvironmentTexture);
    environment.texture = import_texture_asset(database, environment.source, std::move(payload));
    environment.source.clear();
    environment.encoded.reset();
}

} // namespace

assets::AssetId ensure_primitive_asset(assets::AssetDatabase &database, assets::PrimitiveKind kind) {
    const auto geometry = primitive_mesh(kind);
    const bool column = kind == PrimitiveKind::Column;
    for (const auto &record : database.records()) {
        const auto *mesh = record.get<StaticMeshAsset>();
        if (!mesh || mesh->primitives.size() != 1 || mesh->slots.size() != 1 || mesh->slots.front().identifier() != surface_slot) continue;
        const auto &primitive = mesh->primitives.front();
        if (primitive.authored_outward_normals && primitive.cylindrical_bounds == column &&
            (primitive.mesh == geometry || (primitive.mesh && same_geometry(*primitive.mesh, *geometry)))) {
            return record.id;
        }
    }
    const auto material = material_asset(database, "Default Surface", {});
    const auto name = available_name(database, primitive_folder, column ? "Column" : "Box");
    return database.create(name, StaticMeshAsset{{{geometry, 0, true, column}}, {{"Surface", material, surface_slot, {}}}},
                           primitive_folder);
}

void migrate_composition_entities(SceneDocument &document, assets::AssetDatabase &database) {
    for (auto &object : document.objects) {
        if (object.shape == Shape::Box || object.shape == Shape::Column) {
            migrate_primitive(object, database, object.shape == Shape::Box ? PrimitiveKind::Box : PrimitiveKind::Column);
        } else if (object.shape == Shape::Mesh) {
            if (!object.components.mesh_renderer) migrate_external_mesh(object, database);
            migrate_mesh_overrides(object, database);
        } else if (is_local_light(object.shape)) {
            if (!object.components.light) {
                const auto kind = object.shape == Shape::PointLight ? LightKind::Point : LightKind::Spot;
                object.components.light = LightComponent{kind, object.light};
            }
            object.shape = Shape::Group;
            object.light = {};
        }
        if (object.components.environment) migrate_environment(*object.components.environment, database);
    }
}

void promote_level_defaults(SceneDocument &document) {
    if (!document.active_camera) {
        auto &camera = append_group(document, "Camera");
        camera.position = document.camera.position;
        camera.components.camera = document.camera;
        camera.components.camera->position = {};
        document.active_camera = camera.id;
    }
    if (!document.active_sun) {
        auto &sun = append_group(document, "Directional Light");
        sun.components.light = LightComponent{LightKind::Directional};
        auto &properties = sun.components.light->properties;
        properties.color = document.directional_color;
        properties.intensity = document.directional_intensity;
        const auto [x, y, z] = document.direction_to_light;
        properties.direction = {-x, -y, -z};
        document.active_sun = sun.id;
    }
}

void migrate_level_entities(SceneDocument &document, assets::AssetDatabase &database) {
    migrate_composition_entities(document, database);
    promote_level_defaults(document);
    if (!document.active_environment && (document.environment.texture || !document.environment.source.empty())) {
        migrate_environment(document.environment, database);
        auto &environment = append_group(document, "Environment");
        environment.components.environment = std::move(document.environment);
        document.active_environment = environment.id;
        document.environment = {};
    }
    document.asset_database.clear();
    resolve_scene_assets(document, database);
}

} // namespace tajs::scene
