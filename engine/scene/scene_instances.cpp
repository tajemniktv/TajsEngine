#include "engine/scene/scene_instances.h"

#include "engine/entity_graph/native_graph_json.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
using document_json::Json;
using Path = std::vector<SceneEntityKey>;

std::optional<EntityRecord> find_entity(EntityWorld const& graph, EntityId id) {
    return graph.contains(id) ? std::optional(graph.record(id)) : std::nullopt;
}

EntityId member_id(EntityId instance, Path const& path) {
    // Fixed byte order makes the persisted selection identity independent of architecture,
    // source iteration order and the process's standard-library hash implementation.
    std::uint64_t hash = 14695981039346656037ULL;
    auto const    append = [&](std::uint64_t value) {
        for (unsigned byte = 0; byte < 8U; ++byte) {
            hash ^= (value >> (byte * 8U)) & 255U;
            hash *= 1099511628211ULL;
        }
    };
    append(instance);
    for (auto const& key : path) {
        append(key.composition.high);
        append(key.composition.low);
        append(key.entity);
    }
    return hash | first_inherited_entity_id;
}

std::string escaped_key(std::string_view key) {
    std::string result;
    for (auto const character : key) {
        if (character == '~') {
            result += "~0";
        } else if (character == '/') {
            result += "~1";
        } else {
            result += character;
        }
    }
    return result;
}

void apply_override(Json& value, ScenePropertyOverride const& property) {
    Json::json_pointer const pointer(property.property);
    auto const&              path = property.property;
    if (path.starts_with("/components/")) {
        auto const separator = path.find('/', std::string_view("/components/").size());
        if (separator != std::string::npos && !value.contains(Json::json_pointer(path.substr(0, separator)))) {
            // The source removed this component. Retain its local intent in the document
            // so undo/reintroduction restores it, without resurrecting a partial component.
            return;
        }
    }
    if (property.value) {
        value[pointer] = document_json::parse_json(*property.value);
    } else if (value.contains(pointer)) {
        auto const parent = pointer.parent_pointer();
        if (!value.at(parent).is_object()) {
            throw std::invalid_argument("Scene overrides cannot remove individual transform coordinates.");
        }
        value.at(parent).erase(pointer.back());
    }
}

void collect_differences(Json const& before, Json const& after, std::string const& path, std::vector<ScenePropertyOverride>& changes) {
    if (before == after) {
        return;
    }
    // Rotation and scale share one affine basis. Keep that basis intact, including shear.
    if (path == "/basis" || path == "/rotation_degrees" || path == "/scale") {
        changes.push_back({path, after.dump()});
    } else if (before.is_object() && after.is_object()) {
        for (auto const& [key, old_value] : before.items()) {
            auto const next = after.find(key);
            auto const child = path + '/' + escaped_key(key);
            if (next == after.end()) {
                if (old_value.is_object() &&
                    (child == "/components" || child == "/components/static_mesh/materials" || child == "/components/terrain/materials")) {
                    collect_differences(old_value, Json::object(), child, changes);
                } else {
                    changes.push_back({child, std::nullopt});
                }
            } else {
                collect_differences(old_value, *next, child, changes);
            }
        }
        for (auto const& [key, new_value] : after.items()) {
            if (!before.contains(key)) {
                auto const child = path + '/' + escaped_key(key);
                if ((path == "/components" || path.empty()) && key != "components") {
                    changes.push_back({child, new_value.dump()});
                } else if (new_value.is_object()) {
                    collect_differences(Json::object(), new_value, child, changes);
                } else {
                    changes.push_back({child, new_value.dump()});
                }
            }
        }
    } else if (before.is_array() && after.is_array() && before.size() == after.size()) {
        for (std::size_t index = 0; index < before.size(); ++index) {
            collect_differences(before[index], after[index], path + '/' + std::to_string(index), changes);
        }
    } else {
        changes.push_back({path, after.dump()});
    }
}

Path source_path(assets::AssetId source, EntityRecord const& member, SceneEntityOrigin const* origin) {
    if (origin == nullptr) {
        return {{source, member.id}};
    }
    Path path{{source, origin->instance}};
    path.insert(path.end(), origin->path.begin(), origin->path.end());
    return path;
}

class Resolver {
public:
    explicit Resolver(assets::AssetDatabase const& database) : database_(database) {}

    ResolvedSceneGraph graph(EntityWorld const& authored) {
        if (authored.scene_projection) {
            return {.graph = authored};
        }
        static_cast<void>(validate_graph(authored));
        ResolvedSceneGraph result;
        result.graph = authored;
        std::vector<EntityId>        resolved_order;
        std::unordered_set<EntityId> used;
        for (auto const& entity : authored.records()) {
            used.insert(entity.id);
        }
        for (auto const& local : authored.records()) {
            if (!local.composition) {
                resolved_order.push_back(local.id);
                continue;
            }
            result.graph.scene_projection = true;
            auto const&                                            instance = *local.composition;
            auto const&                                            source = asset(instance.source);
            auto const                                             members = source.graph.records();
            std::unordered_map<EntityId, EntityId>                 remapping;
            std::unordered_map<EntityId, Path>                     paths;
            std::unordered_map<EntityId, SceneEntityOrigin const*> source_origins;
            for (auto const& origin : source.origins) {
                source_origins.emplace(origin.entity, &origin);
            }
            for (auto const& entity : members) {
                auto const origin = source_origins.find(entity.id);
                auto       path = source_path(instance.source, entity, origin == source_origins.end() ? nullptr : origin->second);
                auto const id = member_id(local.id, path);
                if (!used.insert(id).second) {
                    throw std::invalid_argument("Scene member identity collides with another entity. Detach or replace the instance.");
                }
                remapping.emplace(entity.id, id);
                paths.emplace(entity.id, std::move(path));
            }
            for (auto const& instance_foliage : source.foliage) {
                auto foliage = instance_foliage;
                foliage.id = member_id(local.id, {{instance.source, foliage.id}});
                foliage.terrain = remapping.at(foliage.terrain);
                if (!used.insert(foliage.id).second) {
                    throw std::invalid_argument("Linked Scene foliage identity collides with another placement.");
                }
                result.foliage.push_back(std::move(foliage));
            }
            auto root = local;
            root.composition.reset();
            resolved_order.push_back(root.id);
            result.graph.replace(std::move(root));
            for (auto const& inherited : members) {
                auto entity = inherited;
                entity.id = remapping.at(inherited.id);
                entity.parent = inherited.parent == 0U ? local.id : remapping.at(inherited.parent);
                entity.composition.reset();
                auto const& path = paths.at(inherited.id);
                auto const  override = std::ranges::find(instance.overrides, path, &SceneEntityOverride::path);
                if (override != instance.overrides.end()) {
                    auto value = native_graph_json::encode_entity(entity);
                    for (auto const& property : override->properties) {
                        apply_override(value, property);
                    }
                    entity = native_graph_json::decode_entity(value);
                }
                // Both source values and override targets are expressed in the source Scene's ID space.
                remap_component_entities(entity.components, remapping, true);
                result.origins.push_back({entity.id, local.id, path});
                resolved_order.push_back(entity.id);
                result.graph.insert(std::move(entity));
            }
        }
        result.graph.reorder(resolved_order);
        static_cast<void>(validate_graph(result.graph));
        return result;
    }

private:
    ResolvedSceneGraph const& asset(assets::AssetId id) {
        if (active_.contains(id)) {
            throw std::invalid_argument("Linked Scenes cannot contain a cyclic source reference.");
        }
        if (auto const cached = cache_.find(id); cached != cache_.end()) {
            return cached->second;
        }
        auto const* record = database_.find(id);
        auto const* composition = record != nullptr ? record->get<assets::SceneAsset>() : nullptr;
        if (composition == nullptr) {
            throw std::invalid_argument(std::format("Missing or incompatible Scene source {}.", assets::asset_id_string(id)));
        }
        active_.insert(id);
        auto resolved = graph(composition->graph);
        resolved.foliage.insert(resolved.foliage.end(), composition->graph.foliage.begin(), composition->graph.foliage.end());
        active_.erase(id);
        return cache_.emplace(id, std::move(resolved)).first->second;
    }

    assets::AssetDatabase const&                                                 database_;
    std::unordered_set<assets::AssetId, assets::AssetIdHash>                     active_;
    std::unordered_map<assets::AssetId, ResolvedSceneGraph, assets::AssetIdHash> cache_;
};

void store_override(LinkedSceneInstance& instance, Path const& path, std::vector<ScenePropertyOverride> changes) {
    if (changes.empty()) {
        return;
    }
    auto entry = std::ranges::find(instance.overrides, path, &SceneEntityOverride::path);
    if (entry == instance.overrides.end()) {
        instance.overrides.push_back({path, {}});
        entry = std::prev(instance.overrides.end());
    }
    for (auto& change : changes) {
        auto const prefix = change.property + '/';
        // A whole-component replacement supersedes its earlier individual field overrides.
        std::erase_if(entry->properties,
                      [&](auto const& previous) { return previous.property == change.property || previous.property.starts_with(prefix); });
        entry->properties.push_back(std::move(change));
    }
}
} // namespace

ResolvedSceneGraph resolve_scene_instances(EntityWorld const& graph, assets::AssetDatabase const& database) {
    return Resolver(database).graph(graph);
}

bool needs_scene_resolution(EntityWorld const& world) {
    return !world.scene_projection && world.registry().count<LinkedSceneInstance>() != 0;
}

SceneDocument instantiate_scene(SceneDocument const& root, assets::AssetDatabase const& database) {
    if (!needs_scene_resolution(root)) {
        return root;
    }
    auto          linked = resolve_scene_instances(root, database);
    SceneDocument live(std::move(linked.graph));
    live.active_camera = root.active_camera;
    live.active_environment = root.active_environment;
    live.active_sun = root.active_sun;
    live.navigation = root.navigation;
    live.foliage = root.foliage;
    live.foliage.insert(live.foliage.end(), linked.foliage.begin(), linked.foliage.end());
    return live;
}

SceneEntityOrigin const* scene_origin(ResolvedSceneGraph const& graph, EntityId entity) {
    auto const found = std::ranges::find(graph.origins, entity, &SceneEntityOrigin::entity);
    return found == graph.origins.end() ? nullptr : &*found;
}

EntityId scene_instance(EntityWorld const& authored, ResolvedSceneGraph const& resolved, EntityId entity) {
    if (auto const local = find_entity(authored, entity); local && local->composition) {
        return entity;
    }
    auto const* origin = scene_origin(resolved, entity);
    return origin != nullptr ? origin->instance : 0U;
}

EntityId place_scene_instance(EntityWorld& graph, assets::AssetDatabase const& database, assets::AssetId source, DirectX::XMFLOAT3 position,
                              EntityId parent) {
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
        (parent != 0U && !graph.contains(parent)) || parent >= first_inherited_entity_id) {
        throw std::invalid_argument("Place a Scene at a finite position beneath a local entity.");
    }
    auto const* record = database.find(source);
    if (record == nullptr || record->kind() != assets::AssetKind::Scene) {
        throw std::invalid_argument("Select a Scene asset to place.");
    }
    auto         staged = graph;
    EntityRecord entity;
    entity.id = allocate_entity_id(staged);
    entity.name = record->name;
    entity.parent = parent;
    entity.position = position;
    entity.composition = LinkedSceneInstance{.source = source};
    auto const id = entity.id;
    staged.insert(std::move(entity));
    if (!staged.scene_projection) {
        static_cast<void>(resolve_scene_instances(staged, database));
    }
    graph = std::move(staged);
    return id;
}

namespace {
// Store references in source space. A nested target has the same deterministic
// identity it would have when resolving the immediate source on its own.
using OriginIndex = std::unordered_map<EntityId, SceneEntityOrigin const*>;
Json override_input(EntityRecord const& record, OriginIndex const& origins, EntityId owner) {
    auto value = native_graph_json::encode_entity(record);
    for_each_authored_component([&](auto d) {
        if constexpr (!d.entity_fields().empty()) {
            auto const& component = record.components.*d.member;
            if (!component) {
                return;
            }
            for (auto const& [name, field] : d.entity_fields()) {
                auto const target = (*component).*field;
                if (!target) {
                    continue;
                }
                auto const origin = origins.find(target);
                if (origin == origins.end() || origin->second->instance != owner) {
                    throw std::invalid_argument("A linked member can only reference entities in the same placement.");
                }
                auto const& path = origin->second->path;
                auto const  first = path.front().entity;
                value["components"][d.field][name] = path.size() == 1 ? first : member_id(first, Path(path.begin() + 1, path.end()));
            }
        }
    });
    value.erase("id");
    value.erase("parent");
    return value;
}
} // namespace

bool store_scene_edits(EntityWorld& authored, ResolvedSceneGraph const& before, EntityWorld const& edited) {
    auto staged = authored;
    staged.next_entity_id = std::max(authored.next_entity_id, edited.next_entity_id);
    staged.scene_projection = false;
    auto const                                        previous_records = before.graph.records();
    auto const                                        edited_records = edited.records();
    std::unordered_map<EntityId, EntityRecord const*> previous_entities, edited_entities;
    OriginIndex                                       inherited_entities;
    for (auto const& entity : previous_records) {
        previous_entities.emplace(entity.id, &entity);
    }
    for (auto const& entity : edited_records) {
        edited_entities.emplace(entity.id, &entity);
    }
    std::unordered_set<EntityId> removed_instances;
    authored.each<LinkedSceneInstance>([&](EntityId id, LinkedSceneInstance const&) {
        if (!edited_entities.contains(id)) {
            removed_instances.insert(id);
        }
    });
    for (auto const& origin : before.origins) {
        inherited_entities.emplace(origin.entity, &origin);
    }
    for (auto const& origin : before.origins) {
        if (removed_instances.contains(origin.instance)) {
            continue;
        }
        auto const  previous_entry = previous_entities.find(origin.entity);
        auto const  next_entry = edited_entities.find(origin.entity);
        auto const* previous = previous_entry == previous_entities.end() ? nullptr : previous_entry->second;
        auto const* next = next_entry == edited_entities.end() ? nullptr : next_entry->second;
        if (previous == nullptr || next == nullptr || previous->parent != next->parent) {
            throw std::invalid_argument("Edit Source or Detach the Scene before deleting or reparenting an inherited entity.");
        }
        auto owner = find_entity(staged, origin.instance);
        if (!owner || !owner->composition) {
            throw std::invalid_argument("The Scene edit no longer belongs to an authored instance.");
        }
        auto                               previous_value = override_input(*previous, inherited_entities, origin.instance);
        auto                               next_value = override_input(*next, inherited_entities, origin.instance);
        std::vector<ScenePropertyOverride> changes;
        collect_differences(previous_value, next_value, "", changes);
        if (std::ranges::any_of(changes, [](auto const& change) { return change.property == "/basis"; })) {
            std::erase_if(changes,
                          [](auto const& change) { return change.property == "/rotation_degrees" || change.property == "/scale"; });
            for (auto const* field : {"rotation_degrees", "scale"}) {
                auto const hint = next_value.find(field);
                changes.push_back({std::string("/") + field, hint == next_value.end() ? std::nullopt : std::optional(hint->dump())});
            }
        }
        store_override(*owner->composition, origin.path, std::move(changes));
        staged.replace(std::move(*owner));
    }
    for (auto const id : authored.entities()) {
        if (!edited_entities.contains(id)) {
            staged.erase(id);
        }
    }
    for (auto const& entity : edited_records) {
        if (inherited_entities.contains(entity.id)) {
            continue;
        }
        if (entity.id >= first_inherited_entity_id || entity.parent >= first_inherited_entity_id) {
            throw std::invalid_argument("Edit Source or Detach the Scene before adding local children beneath inherited entities.");
        }
        if (staged.contains(entity.id)) {
            auto local = entity;
            if (auto const* instance = staged.try_get<LinkedSceneInstance>(entity.id)) {
                local.composition = *instance;
            }
            staged.replace(std::move(local));
        } else {
            staged.insert(entity);
        }
    }
    static_cast<void>(validate_graph(staged));
    if (native_graph_json::encode(staged) == native_graph_json::encode(authored)) {
        return false;
    }
    authored = std::move(staged);
    return true;
}

bool store_scene_edits(SceneDocument& authored, ResolvedSceneGraph const& before, SceneDocument const& edited) {
    auto       staged = authored;
    bool const graph_changed = store_scene_edits(static_cast<EntityWorld&>(staged), before, edited);
    staged.active_camera = edited.active_camera;
    staged.active_environment = edited.active_environment;
    staged.active_sun = edited.active_sun;
    staged.foliage = edited.foliage;
    std::erase_if(staged.foliage, [&](auto const& instance) {
        return instance.id >= first_inherited_entity_id || !geometry_component(staged, instance.terrain);
    });
    for (auto* active : {&staged.active_camera, &staged.active_environment, &staged.active_sun}) {
        auto const* origin = scene_origin(before, *active);
        if ((origin != nullptr && !staged.contains(origin->instance)) || (before.graph.contains(*active) && !edited.contains(*active))) {
            *active = 0;
        }
    }
    bool const changed = graph_changed || staged.active_camera != authored.active_camera ||
                         staged.active_environment != authored.active_environment || staged.active_sun != authored.active_sun ||
                         staged.foliage != authored.foliage;
    if (changed) {
        authored = std::move(staged);
    }
    return changed;
}

bool revert_scene_overrides(EntityWorld& graph, assets::AssetDatabase const& database, EntityId entity) {
    auto const  resolved = resolve_scene_instances(graph, database);
    auto const  id = scene_instance(graph, resolved, entity);
    auto const* current = graph.try_get<LinkedSceneInstance>(id);
    if (!current) {
        throw std::invalid_argument("Select a linked Scene or one of its inherited entities.");
    }
    auto instance = *current;
    bool changed = false;
    if (entity == id) {
        changed = !instance.overrides.empty();
        instance.overrides.clear();
    } else if (auto const* origin = scene_origin(resolved, entity)) {
        changed = std::erase_if(instance.overrides, [&](auto const& entry) { return entry.path == origin->path; }) != 0U;
    }
    if (changed) {
        graph.set<LinkedSceneInstance>(id, std::move(instance));
    }
    return changed;
}

namespace {
bool detach_instance(EntityWorld& graph, assets::AssetDatabase const& database, EntityId instance,
                     std::unordered_map<EntityId, EntityId>* detached_ids,
                     std::vector<TerrainFoliageInstance>*    detached_foliage = nullptr) {
    auto const* owner = graph.try_get<LinkedSceneInstance>(instance);
    if (owner == nullptr) {
        throw std::invalid_argument("Select the linked Scene root to detach.");
    }
    auto const                             resolved = resolve_scene_instances(graph, database);
    auto                                   staged = graph;
    std::unordered_map<EntityId, EntityId> remapping{{instance, instance}};
    for (auto const& origin : resolved.origins) {
        if (origin.instance == instance) {
            remapping.emplace(origin.entity, allocate_entity_id(staged));
        }
    }
    for (auto const& entity : resolved.graph.records()) {
        auto const target = remapping.find(entity.id);
        if (target == remapping.end()) {
            continue;
        }
        auto local = entity;
        local.id = target->second;
        remap_component_entities(local.components, remapping);
        local.composition.reset();
        if (auto const parent = remapping.find(local.parent); parent != remapping.end()) {
            local.parent = parent->second;
        }
        if (local.id == instance) {
            staged.replace(std::move(local));
        } else {
            staged.insert(std::move(local));
        }
    }
    static_cast<void>(validate_graph(staged));
    graph = std::move(staged);
    if (detached_ids != nullptr) {
        if (detached_foliage) {
            for (auto foliage : resolved.foliage) {
                if (auto const terrain = remapping.find(foliage.terrain); terrain != remapping.end()) {
                    foliage.id = allocate_entity_id(graph);
                    foliage.terrain = terrain->second;
                    detached_foliage->push_back(foliage);
                }
            }
        }
        *detached_ids = std::move(remapping);
    }
    return true;
}
} // namespace

bool detach_scene_instance(EntityWorld& graph, assets::AssetDatabase const& database, EntityId instance) {
    return detach_instance(graph, database, instance, nullptr);
}

bool detach_scene_instance(SceneDocument& level, assets::AssetDatabase const& database, EntityId instance) {
    auto                                   staged = level;
    std::unordered_map<EntityId, EntityId> remapping;
    auto const                             changed = detach_instance(staged, database, instance, &remapping, &staged.foliage);
    for (auto* active : {&staged.active_camera, &staged.active_environment, &staged.active_sun}) {
        if (auto const found = remapping.find(*active); found != remapping.end()) {
            *active = found->second;
        }
    }
    level = std::move(staged);
    return changed;
}

bool store_source_context_edits(SceneDocument& source, ResolvedSceneGraph const& context, SceneDocument const& displayed,
                                SceneDocument const& edited, EntityId placement, assets::AssetDatabase const& database) {
    auto const resolved = resolve_scene_instances(source, database);
    auto       draft = source;
    static_cast<EntityWorld&>(draft) = resolved.graph;
    std::unordered_map<EntityId, EntityId> members;
    for (auto const& origin : context.origins) {
        if (origin.instance != placement || origin.path.empty()) {
            continue;
        }
        auto const& first = origin.path.front();
        if (origin.path.size() == 1) {
            members.emplace(origin.entity, first.entity);
        } else {
            auto const path = std::span(origin.path).subspan(1);
            auto const nested = std::ranges::find_if(resolved.origins, [&](SceneEntityOrigin const& candidate) {
                return candidate.instance == first.entity && std::ranges::equal(candidate.path, path);
            });
            if (nested != resolved.origins.end()) {
                members.emplace(origin.entity, nested->entity);
            }
        }
    }

    for (auto const& entity : edited.records()) {
        if (!context.graph.contains(entity.id)) {
            members.emplace(entity.id, allocate_entity_id(draft));
        }
    }
    auto const local_parent = [&](EntityId id) -> EntityId {
        if (!id) {
            return 0;
        }
        if (auto const parent = members.find(id); parent != members.end()) {
            return parent->second;
        }
        if (id == placement) {
            return 0;
        }
        throw std::invalid_argument("Choose a parent in the source Scene.");
    };
    for (auto const& previous : context.graph.records()) {
        auto const next = find_entity(edited, previous.id);
        auto const before = native_graph_json::encode_entity(previous);
        auto const after = next ? native_graph_json::encode_entity(*next) : Json{};
        if (before == after) {
            continue;
        }
        auto const member = members.find(previous.id);
        if (member == members.end()) {
            throw std::invalid_argument("Select a member of the source Scene or exit source editing.");
        }
        if (!next) {
            draft.erase(member->second);
            continue;
        }
        auto                               entity = draft.record(member->second);
        auto                               authored = native_graph_json::encode_entity(entity);
        std::vector<ScenePropertyOverride> changes;
        auto                               in_source = [&](EntityRecord record) {
            remap_component_entities(record.components, members, true);
            return native_graph_json::encode_entity(record);
        };
        collect_differences(in_source(previous), in_source(*next), "", changes);
        for (auto const& change : changes) {
            if (change.property == "/parent") {
                entity.parent = local_parent(next->parent);
                continue;
            }
            apply_override(authored, change);
        }
        auto local = native_graph_json::decode_entity(authored);
        local.parent = entity.parent;
        draft.replace(std::move(local));
    }
    for (auto const& entity : edited.records()) {
        if (!context.graph.contains(entity.id)) {
            auto local = entity;
            local.id = members.at(entity.id);
            remap_component_entities(local.components, members, true);
            local.parent = local_parent(entity.parent);
            draft.insert(std::move(local));
        }
    }
    for (auto const selector : {&SceneDocument::active_camera, &SceneDocument::active_environment, &SceneDocument::active_sun}) {
        auto const id = edited.*selector;
        if (id != displayed.*selector) {
            if (id) {
                auto const member = members.find(id);
                if (member == members.end()) {
                    throw std::invalid_argument("Select an active component from the source Scene.");
                }
                draft.*selector = member->second;
            } else if (auto const member = members.find(displayed.*selector);
                       member != members.end() && draft.*selector == member->second) {
                draft.*selector = 0;
            }
        }
    }
    return store_scene_edits(source, resolved, draft);
}
} // namespace tajs::scene
