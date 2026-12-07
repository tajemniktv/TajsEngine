#include "engine/scene/authoring.h"
#include "engine/scene/composition.h"

#include "engine/scene/components.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/primitive_authoring.h"
#include "engine/platform/image.h"
#include <cwchar>
#include "engine/core/units.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tajs::scene {
namespace {
float& axis(DirectX::XMFLOAT3& vector, unsigned const component) {
    switch (component) {
        case 0U:
            return vector.x;
        case 1U:
            return vector.y;
        case 2U:
            return vector.z;
        default:
            throw std::invalid_argument("This property has three components.");
    }
}

template <class Component> struct NumericComponentProperty {
    std::string_view key;
    float Component::* member;
    bool               distance = false;
};

constexpr std::array camera_properties{
    NumericComponentProperty<CameraComponent>{"camera.near", &CameraComponent::near_distance_m, true},
    NumericComponentProperty<CameraComponent>{"camera.far", &CameraComponent::far_distance_m, true},
    NumericComponentProperty<CameraComponent>{"camera.fov", &CameraComponent::vertical_fov_degrees},
};

constexpr std::array environment_properties{
    NumericComponentProperty<Environment>{"environment.strength", &Environment::strength},
    NumericComponentProperty<Environment>{"environment.yaw", &Environment::yaw_degrees},
};

template <class Component, std::size_t Count>
bool edit_component_number(EntityWorld& document, EntityId entity, std::array<NumericComponentProperty<Component>, Count> const& properties,
                           std::string_view key, std::string_view input, void (*validate)(Component const&)) {
    auto const* component = document.try_get<Component>(entity);
    auto const  field = std::ranges::find(properties, key, &NumericComponentProperty<Component>::key);
    if (!component || field == properties.end()) {
        throw std::invalid_argument(std::format("The entity does not expose property '{}'.", key));
    }
    float const next = field->distance ? parse_distance_meters(input) : parse_finite_number(input);
    if ((*component).*field->member == next) {
        return false;
    }
    auto staged = *component;
    staged.*field->member = next;
    validate(staged);
    document.set<Component>(entity, std::move(staged));
    return true;
}

} // namespace

bool set_entity_name(EntityWorld& document, EntityId const entity, std::string_view const name) {
    if (name.find_first_of("\r\n") != std::string_view::npos || name.find('\0') != std::string_view::npos) {
        throw std::invalid_argument("An entity name must fit on one line.");
    }
    auto const& current = document.get<NameComponent>(entity).value;
    if (current == name) {
        return false;
    }
    document.set<NameComponent>(entity, NameComponent{std::string(name)});
    return true;
}

bool set_local_position_component(EntityWorld& document, EntityId const entity, unsigned const component, std::string_view const distance) {
    auto const position = parse_distance_meters(distance);
    auto       transform = document.get<TransformComponent>(entity);
    if (axis(transform.position, component) == position) {
        return false;
    }
    axis(transform.position, component) = position;
    document.set<TransformComponent>(entity, std::move(transform));
    return true;
}

bool apply_property_edit(EntityWorld& document, PropertyEdit const& edit) {
    if (auto const mesh_property = std::ranges::find(static_mesh_properties, edit.property, &StaticMeshProperty::key);
        mesh_property != static_mesh_properties.end()) {
        auto const* mesh = document.try_get<StaticMeshComponent>(edit.entity);
        if (mesh == nullptr) {
            throw std::invalid_argument("Select an entity with a Static Mesh Component.");
        }
        if (edit.value && *edit.value != "true" && *edit.value != "false") {
            throw std::invalid_argument("Enter true or false for this property.");
        }
        bool const requested = edit.value ? *edit.value == "true" : mesh_property->default_value;
        auto const current = (*mesh).*mesh_property->field;
        if (current == requested) {
            return false;
        }
        document.patch<StaticMeshComponent>(edit.entity, [&](auto& component) { component.*mesh_property->field = requested; });
        return true;
    }
    if (edit.value) {
        auto const& value = *edit.value;
        if (edit.property == "name") {
            return set_entity_name(document, edit.entity, value);
        }
        if (auto const component = std::ranges::find(local_position_properties, edit.property);
            component != local_position_properties.end()) {
            return set_local_position_component(document, edit.entity, static_cast<unsigned>(component - local_position_properties.begin()),
                                                value);
        }
        if (auto const rotation = std::ranges::find(local_rotation_properties, edit.property);
            rotation != local_rotation_properties.end()) {
            return set_local_rotation_axis(document, edit.entity, static_cast<unsigned>(rotation - local_rotation_properties.begin()),
                                           parse_finite_number(value));
        }
        if (auto const scale = std::ranges::find(local_scale_properties, edit.property); scale != local_scale_properties.end()) {
            return set_local_scale_axis(document, edit.entity, static_cast<unsigned>(scale - local_scale_properties.begin()),
                                        parse_finite_number(value));
        }
        if (edit.property.starts_with("camera.")) {
            return edit_component_number(document, edit.entity, camera_properties, edit.property, value, validate_camera_clip);
        }
        if (edit.property.starts_with("environment.")) {
            return edit_component_number(document, edit.entity, environment_properties, edit.property, value, validate_environment);
        }
        if (auto const* light = document.try_get<LightComponent>(edit.entity); light && edit.property.starts_with("light.")) {
            auto       staged = *light;
            auto const channel = std::ranges::find(light_color_properties, edit.property);
            if (edit.property == "light.casts_shadows") {
                if (value != "true" && value != "false") {
                    throw std::invalid_argument("Expected true or false.");
                }
                staged.properties.shadows = value == "true";
            } else {
                float* target = nullptr;
                if (channel != light_color_properties.end()) {
                    target = &axis(staged.properties.color, static_cast<unsigned>(channel - light_color_properties.begin()));
                } else if (edit.property == "light.intensity") {
                    target = &staged.properties.intensity;
                } else if (edit.property == "light.range" && staged.kind != LightKind::Directional) {
                    target = &staged.properties.range;
                } else if (edit.property == "light.inner_angle" && staged.kind == LightKind::Spot) {
                    target = &staged.properties.inner_degrees;
                } else if (edit.property == "light.outer_angle" && staged.kind == LightKind::Spot) {
                    target = &staged.properties.outer_degrees;
                }
                if (target == nullptr) {
                    throw std::invalid_argument("This light does not expose that property.");
                }
                float const next = edit.property == "light.range" ? parse_distance_meters(value) : parse_finite_number(value);
                if (*target == next) {
                    return false;
                }
                *target = next;
            }
            validate_light(staged.kind, staged.properties);
            document.set<LightComponent>(edit.entity, std::move(staged));
            return true;
        }
    }
    throw std::invalid_argument(std::format("Unsupported property {} '{}'.", edit.value ? "edit for" : "reset for", edit.property));
}

bool apply_property_edits(EntityWorld& document, std::span<PropertyEdit const> edits) {
    if (edits.empty()) {
        return false;
    }
    auto staged = document;
    bool changed = false;
    for (auto const& edit : edits) {
        try {
            if (apply_property_edit(staged, edit)) {
                changed = true;
            }
        } catch (std::exception const& error) {
            throw std::invalid_argument(std::format("Entity {} property '{}': {}", edit.entity, edit.property, error.what()));
        }
    }
    if (changed) {
        document = std::move(staged);
    }
    return changed;
}

EntityId create_entity(EntityWorld& document, assets::AssetDatabase& database, EntityTemplate kind, DirectX::XMFLOAT3 position) {
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
        throw std::invalid_argument("Entity position must be finite.");
    }
    auto const&  descriptor = entity_template_descriptors.at(static_cast<unsigned>(kind));
    EntityRecord entity;
    entity.name = descriptor.label;
    entity.position = position;
    if (auto const component = descriptor.component) {
        assets::AssetId mesh;
        if (*component == ComponentKind::StaticMesh) {
            mesh = ensure_primitive_asset(database,
                                          kind == EntityTemplate::Column ? assets::PrimitiveKind::Column : assets::PrimitiveKind::Box);
        }
        attach_component(entity.components, *component, mesh);
        if (kind == EntityTemplate::Column) {
            DirectX::XMStoreFloat4x4(&entity.local_basis, DirectX::XMMatrixScaling(.5F, 1.8F, .5F));
        } else if (kind == EntityTemplate::SpotLight || kind == EntityTemplate::DirectionalLight) {
            DirectX::XMStoreFloat4x4(&entity.local_basis, forward_rotation(DirectX::XMVectorSet(0.0F, -1.0F, 0.0F, 0.0F)));
        }
    }
    entity.id = allocate_entity_id(document);
    return document.insert(std::move(entity));
}

EntityId duplicate_entity(EntityWorld& document, EntityId const root) {
    if (document.composition_projection || root >= first_composition_entity_id) {
        throw std::invalid_argument("Duplicate an authored entity. Edit Source or Detach before duplicating an inherited entity.");
    }
    if (!document.contains(root)) {
        throw std::invalid_argument("Select an entity to duplicate.");
    }
    static_cast<void>(validate_graph(document));

    std::unordered_map<EntityId, std::vector<EntityId>> children;
    document.each<ParentComponent>([&](EntityId id, ParentComponent const& parent) {
        if (parent.entity) {
            children[parent.entity].push_back(id);
        }
    });
    std::vector<EntityId>                  subtree{root};
    std::unordered_map<EntityId, EntityId> remapping{{root, 0}};
    for (std::size_t index = 0; index < subtree.size(); ++index) {
        if (auto const found = children.find(subtree[index]); found != children.end()) {
            for (auto const child : found->second) {
                remapping.emplace(child, 0);
                subtree.push_back(child);
            }
        }
    }

    std::unordered_set<std::string_view> names;
    document.each<NameComponent>([&](EntityId, NameComponent const& name) { names.insert(name.value); });
    auto const& source_name = document.get<NameComponent>(root).value;
    auto const  base_name = std::format("{} Copy", source_name.empty() ? std::string_view("Entity") : std::string_view(source_name));
    auto        copy_name = base_name;
    for (std::size_t suffix = 2; names.contains(copy_name); ++suffix) {
        copy_name = std::format("{} {}", base_name, suffix);
    }

    auto staged = document;
    staged.reserve(staged.size() + subtree.size());
    // Allocate the complete mapping before inserting: document order need not place
    // parents before children. Keep the copies in the source's document order.
    for (auto const id : document.entities()) {
        if (auto const found = remapping.find(id); found != remapping.end()) {
            found->second = allocate_entity_id(staged);
        }
    }
    for (auto const id : document.entities()) {
        auto const found = remapping.find(id);
        if (found == remapping.end()) {
            continue;
        }
        auto copy = document.record(id);
        copy.id = found->second;
        if (auto const parent = remapping.find(copy.parent); parent != remapping.end()) {
            copy.parent = parent->second;
        }
        if (id == root) {
            copy.name = copy_name;
        }
        // Override paths identify source entities, so copy them unchanged. The new
        // instance ID gives its resolved members independent identities.
        staged.insert(std::move(copy));
    }
    static_cast<void>(validate_graph(staged));
    auto const copied_root = remapping.at(root);
    document = std::move(staged);
    return copied_root;
}

EntityId place_asset(EntityWorld& document, assets::AssetDatabase const& database, assets::AssetId id, DirectX::XMFLOAT3 position) {
    auto const* record = database.find(id);
    if (record == nullptr) {
        throw std::invalid_argument("Unknown asset ID.");
    }
    if (record->kind() == assets::AssetKind::StaticMesh) {
        return place_mesh(document, id, record->name, position);
    }
    if (record->kind() == assets::AssetKind::Composition) {
        return place_composition_instance(document, database, id, position);
    }
    throw std::invalid_argument("Select a Static Mesh or Composition to place.");
}

bool assign_entity_mesh(EntityWorld& document, assets::AssetDatabase const& database, EntityId const entity, assets::AssetId const mesh) {
    auto const* component = document.try_get<StaticMeshComponent>(entity);
    auto const* record = database.find(mesh);
    if (!component || record == nullptr || record->kind() != assets::AssetKind::StaticMesh) {
        throw std::invalid_argument("Assign a mesh asset to an attached Static Mesh component.");
    }
    if (component->mesh == mesh) {
        return false;
    }
    document.patch<StaticMeshComponent>(entity, [&](auto& value) {
        value.mesh = mesh;
        value.materials.clear();
    });
    return true;
}

bool assign_entity_environment_texture(EntityWorld& document, assets::AssetDatabase const& database, EntityId const entity,
                                       assets::AssetId const texture) {
    auto const* component = document.try_get<Environment>(entity);
    auto const* record = database.find(texture);
    if (!component || (texture && (record == nullptr || record->kind() != assets::AssetKind::EnvironmentTexture))) {
        throw std::invalid_argument("Assign an Environment Texture asset to an attached Environment component.");
    }
    if (component->texture == texture) {
        return false;
    }
    document.patch<Environment>(entity, [&](auto& value) { value.texture = texture; });
    return true;
}

void set_level_environment(LevelDocument& document, assets::AssetDatabase const& database, Environment environment) {
    validate_environment(environment);
    if (environment.texture) {
        if (auto const* record = database.find(environment.texture);
            record == nullptr || record->kind() != assets::AssetKind::EnvironmentTexture) {
            throw std::invalid_argument("Select an environment texture asset.");
        }
    }
    if (authored_environment(document) != nullptr) {
        document.set<Environment>(document.active_environment, std::move(environment));
    } else if (environment != Environment{}) {
        EntityRecord entity;
        entity.name = "Environment";
        entity.id = allocate_entity_id(document);
        entity.components.environment = environment;
        document.active_environment = document.insert(std::move(entity));
    }
}

void replace_composition_graph(assets::AssetDatabase& database, assets::AssetId id, EntityWorld graph) {
    auto const* record = database.find(id);
    if (record == nullptr || record->kind() != assets::AssetKind::Composition) {
        throw std::invalid_argument("Select a Composition.");
    }
    validate_authored_graph(graph, database);
    database.replace(id, assets::CompositionAsset{.graph = std::move(graph)});
}

bool asset_edit_requires_graph(AssetEdit const& edit) {
    using enum AssetOperation;
    switch (edit.operation) {
        case Create:
            return edit.kind == assets::AssetKind::Composition;
        case UpdateComposition:
        case CreateSlotInstance:
        case AssignMaterial:
            return true;
        default:
            return false;
    }
}

AssetEditResult apply_asset_edit(EntityWorld& document, assets::AssetDatabase& database, AssetEdit const& edit) {
    using enum AssetOperation;
    switch (edit.operation) {
        case Create:
            if (edit.kind == assets::AssetKind::Composition) {
                return {.selected = database.create(edit.value.value_or(""), capture_composition(document, edit.entity), L"Compositions")};
            }
            break;
        case UpdateComposition: {
            replace_composition_graph(database, edit.asset, capture_subgraph(document, edit.entity));
            return {.selected = edit.asset};
        }
        case CreateSlotInstance:
        case AssignMaterial: {
            auto const* component = document.try_get<StaticMeshComponent>(edit.entity);
            auto const* mesh_record = component ? database.find(component->mesh) : nullptr;
            auto const* mesh = mesh_record != nullptr ? mesh_record->get<assets::StaticMeshAsset>() : nullptr;
            if (mesh == nullptr) {
                throw std::invalid_argument("Select an entity with a Static Mesh Component.");
            }
            auto const& slot = edit.property;
            if (std::ranges::find(mesh->slots, slot, &assets::MaterialSlot::identifier) == mesh->slots.end()) {
                throw std::invalid_argument("The material slot is missing.");
            }
            auto        material = edit.asset;
            auto const* record = database.find(material);
            if ((material || edit.operation == CreateSlotInstance) &&
                (record == nullptr ||
                 (record->kind() != assets::AssetKind::Material && record->kind() != assets::AssetKind::MaterialInstance))) {
                throw std::invalid_argument("Select a Material or Material Instance for the slot.");
            }
            if (edit.operation == CreateSlotInstance) {
                material = database.create(edit.value.value_or(""), assets::MaterialInstanceAsset{.parent = edit.asset}, L"Materials");
            }
            set_material_slot(document, edit.entity, slot, material);
            return {.selected = material, .affects_world = true, .level_changed = true};
        }
        case Delete:
            if (std::ranges::contains(graph_asset_references(document), edit.asset)) {
                throw std::invalid_argument("Remove the asset's entity references before deleting it.");
            }
            break;
        default:
            break;
    }
    return apply_asset_edit(database, edit);
}

AssetEditResult apply_asset_edit(assets::AssetDatabase& database, AssetEdit const& edit) {
    using enum AssetOperation;
    if (asset_edit_requires_graph(edit)) {
        throw std::invalid_argument("This asset edit requires an entity graph.");
    }
    auto const* record = database.find(edit.asset);
    if (record == nullptr && edit.operation != Create) {
        throw std::invalid_argument("Unknown asset ID.");
    }
    AssetEditResult result{.selected = edit.asset};
    auto const      value = edit.value.value_or("");
    switch (edit.operation) {
        case Create:
            if (edit.kind == assets::AssetKind::Material) {
                result.selected = database.create(value, assets::MaterialAsset{}, L"Materials");
            } else if (edit.kind == assets::AssetKind::MaterialInstance) {
                result.selected = database.create(value, assets::MaterialInstanceAsset{.parent = edit.reference}, L"Materials");
            } else {
                throw std::invalid_argument("Import meshes and textures from source.");
            }
            break;
        case Duplicate:
            result.selected = database.duplicate(edit.asset, value);
            break;
        case Rename:
            database.rename(edit.asset, value);
            break;
        case Move: {
            auto const folder = std::u8string(value.begin(), value.end());
            database.move(edit.asset, std::filesystem::path(folder));
            break;
        }
        case Delete:
            database.erase(edit.asset);
            result.selected = {};
            break;
        case SetMaterialParent: {
            auto const* asset = record->get<assets::MaterialInstanceAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a material instance.");
            }
            auto instance = *asset;
            instance.parent = edit.reference;
            database.replace(edit.asset, std::move(instance));
            result.affects_world = true;
            break;
        }
        case SetMaterialParameter:
            result.changed = database.set_material_parameter(edit.asset, edit.property,
                                                             edit.value ? std::optional<std::string_view>(value) : std::nullopt);
            result.affects_world = true;
            break;
        case SetMaterialTexture: {
            auto const binding = edit.texture ? edit.texture
                                 : edit.value ? std::optional(assets::AssetTextureBinding{.texture = edit.reference})
                                              : std::nullopt;
            database.set_material_texture(edit.asset, edit.property, binding);
            result.affects_world = true;
            break;
        }
        case SetMeshSlotMaterial: {
            auto const* asset = record->get<assets::StaticMeshAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a static mesh.");
            }
            auto       mesh = *asset;
            auto const slot = std::ranges::find(mesh.slots, edit.property, &assets::MaterialSlot::identifier);
            if (slot == mesh.slots.end()) {
                throw std::invalid_argument("The material slot is no longer on this mesh.");
            }
            if (slot->material == edit.reference) {
                return {.selected = edit.asset, .changed = false};
            }
            slot->material = edit.reference;
            database.replace(edit.asset, std::move(mesh));
            result.affects_world = true;
            break;
        }
        case SetMeshCollision: {
            auto const* asset = record->get<assets::StaticMeshAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a mesh and a collision mode.");
            }
            if (asset->collision == edit.collision) {
                return {.selected = edit.asset, .changed = false};
            }
            auto mesh = *asset;
            mesh.collision = edit.collision;
            database.replace(edit.asset, std::move(mesh));
            break;
        }
        case SetMeshBuildSetting: {
            auto const* asset = record->get<assets::StaticMeshAsset>();
            if (asset == nullptr) {
                throw std::invalid_argument("Select a Static Mesh asset.");
            }
            auto mesh = *asset;
            if (edit.property == "geometry.weld_vertices") {
                if (edit.value && value != "true" && value != "false") {
                    throw std::invalid_argument("Enter true or false.");
                }
                bool const weld = value == "true";
                if (weld == mesh.weld_vertices) {
                    return {.selected = edit.asset, .changed = false};
                }
                mesh.weld_vertices = weld;
            } else if (edit.property == "collision.bounds_padding_m") {
                auto const padding = edit.value ? parse_distance_meters(value) : 0.F;
                if (padding == mesh.collision_padding_m) {
                    return {.selected = edit.asset, .changed = false};
                }
                mesh.collision_padding_m = padding;
            } else {
                throw std::invalid_argument("Unknown mesh build setting.");
            }
            database.replace(edit.asset, std::move(mesh));
            break;
        }
        case SetTextureColorSpace:
        case SetTextureCompression:
        case SetTextureMipmaps: {
            auto const* asset = record->get<assets::Texture2DAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a Texture 2D asset.");
            }
            auto texture = *asset;
            if (edit.operation == SetTextureColorSpace) {
                if (value == "srgb") {
                    texture.color_space = assets::TextureColorSpace::SRgb;
                } else if (value == "linear") {
                    texture.color_space = assets::TextureColorSpace::Linear;
                } else if (value == "automatic") {
                    texture.color_space = assets::TextureColorSpace::Automatic;
                } else {
                    throw std::invalid_argument("Expected automatic, srgb, or linear.");
                }
            } else if (edit.operation == SetTextureCompression) {
                using enum assets::TextureCompression;
                if (value == "none") {
                    texture.compression = None;
                } else if (value == "bc1") {
                    texture.compression = BC1;
                } else if (value == "bc3") {
                    texture.compression = BC3;
                } else if (value == "bc5") {
                    texture.compression = BC5;
                } else if (value == "bc7") {
                    texture.compression = BC7;
                } else {
                    throw std::invalid_argument("Expected none, bc1, bc3, bc5, or bc7.");
                }
                if (texture.compression != None) {
                    if (auto const [width, height] = platform::texture_image_dimensions(texture.image->encoded);
                        width % 4U != 0U || height % 4U != 0U) {
                        throw std::invalid_argument("Block compression needs width and height divisible by four.");
                    }
                    if (texture.compression == BC5 && texture.color_space == assets::TextureColorSpace::SRgb) {
                        throw std::invalid_argument("BC5 needs a linear or automatic color space.");
                    }
                }
            } else if (value == "true" || value == "false") {
                texture.generate_mips = value == "true";
            } else {
                throw std::invalid_argument("Mip generation expects true or false.");
            }
            if (texture.compression == assets::TextureCompression::BC5 && texture.color_space == assets::TextureColorSpace::SRgb) {
                throw std::invalid_argument("BC5 needs a linear or automatic color space.");
            }
            database.replace(edit.asset, std::move(texture));
            result.affects_world = true;
            break;
        }
        case UpdateComposition:
        case CreateSlotInstance:
        case AssignMaterial:
            throw std::invalid_argument("This asset edit requires an entity graph.");
    }
    return result;
}
} // namespace tajs::scene
