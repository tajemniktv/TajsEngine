#include "engine/scene/composition.h"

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
using Path = std::vector<CompositionEntityKey>;

EntityRecord const* find_entity(EntityGraph const& graph, EntityId id) {
    auto const found = std::ranges::find(graph.objects, id, &EntityRecord::id);
    return found == graph.objects.end() ? nullptr : &*found;
}

EntityRecord* find_entity(EntityGraph& graph, EntityId id) {
    auto const found = std::ranges::find(graph.objects, id, &EntityRecord::id);
    return found == graph.objects.end() ? nullptr : &*found;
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
    return hash | first_composition_entity_id;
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

void apply_override(Json& value, CompositionPropertyOverride const& property) {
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
            throw std::invalid_argument("Composition overrides cannot remove individual transform coordinates.");
        }
        value.at(parent).erase(pointer.back());
    }
}

void collect_differences(Json const& before, Json const& after, std::string const& path,
                         std::vector<CompositionPropertyOverride>& changes) {
    if (before == after) {
        return;
    }
    // Rotation and scale share one affine basis. Keep that basis intact, including shear.
    if (path == "/basis" || path == "/rotation_degrees") {
        changes.push_back({path, after.dump()});
    } else if (before.is_object() && after.is_object()) {
        for (auto const& [key, old_value] : before.items()) {
            auto const next = after.find(key);
            auto const child = path + '/' + escaped_key(key);
            if (next == after.end()) {
                if (old_value.is_object() && (child == "/components" || child == "/components/static_mesh/materials")) {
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

Path source_path(assets::AssetId source, EntityRecord const& member, CompositionEntityOrigin const* origin) {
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

    ResolvedCompositionGraph graph(EntityGraph const& authored) {
        if (authored.composition_projection) {
            return {.graph = authored};
        }
        static_cast<void>(validate_graph(authored));
        ResolvedCompositionGraph result;
        result.graph.next_entity_id = authored.next_entity_id;
        std::unordered_set<EntityId> used;
        for (auto const& entity : authored.objects) {
            used.insert(entity.id);
        }
        for (auto const& local : authored.objects) {
            if (!local.composition) {
                result.graph.objects.push_back(local);
                continue;
            }
            result.graph.composition_projection = true;
            auto const&           instance = *local.composition;
            auto const&           source = asset(instance.source);
            std::vector<EntityId> roots;
            for (auto const& entity : source.graph.objects) {
                if (entity.parent == 0U) {
                    roots.push_back(entity.id);
                }
            }
            if (roots.empty()) {
                throw std::invalid_argument("A linked Composition needs at least one root entity.");
            }
            bool const                                                   merge_root = roots.size() == 1U;
            std::unordered_map<EntityId, EntityId>                       remapping;
            std::unordered_map<EntityId, Path>                           paths;
            std::unordered_map<EntityId, CompositionEntityOrigin const*> source_origins;
            for (auto const& origin : source.origins) {
                source_origins.emplace(origin.entity, &origin);
            }
            for (auto const& entity : source.graph.objects) {
                auto const origin = source_origins.find(entity.id);
                auto       path = source_path(instance.source, entity, origin == source_origins.end() ? nullptr : origin->second);
                auto const id = merge_root && entity.id == roots.front() ? local.id : member_id(local.id, path);
                if (id != local.id && !used.insert(id).second) {
                    throw std::invalid_argument(
                        "Composition member identity collides with another entity. Detach or replace the instance.");
                }
                remapping.emplace(entity.id, id);
                paths.emplace(entity.id, std::move(path));
            }
            if (!merge_root) {
                auto root = local;
                root.composition.reset();
                result.graph.objects.push_back(std::move(root));
            }
            for (auto const& inherited : source.graph.objects) {
                auto entity = inherited;
                entity.id = remapping.at(inherited.id);
                entity.parent = inherited.parent == 0U ? local.id : remapping.at(inherited.parent);
                entity.composition.reset();
                auto const& path = paths.at(inherited.id);
                auto        value = native_graph_json::encode_entity(entity);
                if (entity.id == local.id) {
                    // Explicit components on an authored wrapper are local additions. Normal
                    // inherited edits are sparse patches, so source fields continue to propagate.
                    auto const local_value = native_graph_json::encode_entity(local);
                    if (local_value.contains("components")) {
                        for (auto const& [kind, component] : local_value.at("components").items()) {
                            value["components"][kind] = component;
                        }
                    }
                }
                if (auto const override = std::ranges::find(instance.overrides, path, &CompositionEntityOverride::path);
                    override != instance.overrides.end()) {
                    for (auto const& property : override->properties) {
                        apply_override(value, property);
                    }
                }
                entity = native_graph_json::decode_entity(value);
                if (entity.id == local.id) {
                    entity.name = local.name;
                    entity.parent = local.parent;
                    entity.position = local.position;
                    entity.local_basis = local.local_basis;
                    entity.authored_rotation_degrees = local.authored_rotation_degrees;
                }
                result.origins.push_back({entity.id, local.id, path});
                result.graph.objects.push_back(std::move(entity));
            }
        }
        static_cast<void>(validate_graph(result.graph));
        return result;
    }

private:
    ResolvedCompositionGraph const& asset(assets::AssetId id) {
        if (active_.contains(id)) {
            throw std::invalid_argument("Linked Compositions cannot contain a cyclic source reference.");
        }
        if (auto const cached = cache_.find(id); cached != cache_.end()) {
            return cached->second;
        }
        auto const* record = database_.find(id);
        auto const* composition = record != nullptr ? record->get<assets::CompositionAsset>() : nullptr;
        if (composition == nullptr) {
            throw std::invalid_argument(std::format("Missing or incompatible Composition source {}.", assets::asset_id_string(id)));
        }
        active_.insert(id);
        auto resolved = graph(composition->graph);
        active_.erase(id);
        return cache_.emplace(id, std::move(resolved)).first->second;
    }

    assets::AssetDatabase const&                                                       database_;
    std::unordered_set<assets::AssetId, assets::AssetIdHash>                           active_;
    std::unordered_map<assets::AssetId, ResolvedCompositionGraph, assets::AssetIdHash> cache_;
};

void store_override(CompositionInstance& instance, Path const& path, std::vector<CompositionPropertyOverride> changes) {
    if (changes.empty()) {
        return;
    }
    auto entry = std::ranges::find(instance.overrides, path, &CompositionEntityOverride::path);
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

ResolvedCompositionGraph resolve_compositions(EntityGraph const& graph, assets::AssetDatabase const& database) {
    return Resolver(database).graph(graph);
}

CompositionEntityOrigin const* composition_origin(ResolvedCompositionGraph const& graph, EntityId entity) {
    auto const found = std::ranges::find(graph.origins, entity, &CompositionEntityOrigin::entity);
    return found == graph.origins.end() ? nullptr : &*found;
}

EntityId composition_instance(EntityGraph const& authored, ResolvedCompositionGraph const& resolved, EntityId entity) {
    if (auto const* local = find_entity(authored, entity); local != nullptr && local->composition) {
        return entity;
    }
    auto const* origin = composition_origin(resolved, entity);
    return origin != nullptr ? origin->instance : 0U;
}

EntityId place_composition_instance(EntityGraph& graph, assets::AssetDatabase const& database, assets::AssetId source,
                                    DirectX::XMFLOAT3 position, EntityId parent) {
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
        (parent != 0U && find_entity(graph, parent) == nullptr) || parent >= first_composition_entity_id) {
        throw std::invalid_argument("Place a Composition at a finite position beneath a local entity.");
    }
    auto const* record = database.find(source);
    if (record == nullptr || record->kind() != assets::AssetKind::Composition) {
        throw std::invalid_argument("Select a Composition asset to place.");
    }
    auto         staged = graph;
    EntityRecord entity;
    entity.id = allocate_entity_id(staged);
    entity.name = record->name;
    entity.parent = parent;
    entity.position = position;
    auto const          source_graph = resolve_compositions(record->get<assets::CompositionAsset>()->graph, database);
    EntityRecord const* source_root = nullptr;
    std::size_t         roots = 0;
    for (auto const& member : source_graph.graph.objects) {
        if (member.parent == 0U) {
            source_root = &member;
            ++roots;
        }
    }
    if (roots == 1U) {
        entity.position = {position.x + source_root->position.x, position.y + source_root->position.y,
                           position.z + source_root->position.z};
        entity.local_basis = source_root->local_basis;
        entity.authored_rotation_degrees = source_root->authored_rotation_degrees;
    }
    entity.composition = CompositionInstance{.source = source};
    auto const id = entity.id;
    staged.objects.push_back(std::move(entity));
    if (!staged.composition_projection) {
        static_cast<void>(resolve_compositions(staged, database));
    }
    graph = std::move(staged);
    return id;
}

bool store_composition_edits(EntityGraph& authored, ResolvedCompositionGraph const& before, EntityGraph const& edited) {
    auto staged = authored;
    staged.next_entity_id = edited.next_entity_id;
    staged.composition_projection = false;
    std::unordered_map<EntityId, EntityRecord const*> previous_entities, edited_entities;
    std::unordered_map<EntityId, std::size_t>         local_indices;
    std::unordered_set<EntityId>                      inherited_entities;
    for (auto const& entity : before.graph.objects) {
        previous_entities.emplace(entity.id, &entity);
    }
    for (auto const& entity : edited.objects) {
        if (!edited_entities.emplace(entity.id, &entity).second) {
            throw std::invalid_argument("Edited entity IDs must remain unique.");
        }
    }
    for (std::size_t index = 0; index < authored.objects.size(); ++index) {
        local_indices.emplace(authored.objects[index].id, index);
    }
    std::unordered_set<EntityId> removed_instances;
    for (auto const& local : authored.objects) {
        if (local.composition && !edited_entities.contains(local.id)) {
            removed_instances.insert(local.id);
        }
    }
    for (auto const& origin : before.origins) {
        inherited_entities.insert(origin.entity);
        if (removed_instances.contains(origin.instance)) {
            continue;
        }
        auto const  previous_entry = previous_entities.find(origin.entity);
        auto const  next_entry = edited_entities.find(origin.entity);
        auto const* previous = previous_entry == previous_entities.end() ? nullptr : previous_entry->second;
        auto const* next = next_entry == edited_entities.end() ? nullptr : next_entry->second;
        if (previous == nullptr || next == nullptr || (origin.entity != origin.instance && previous->parent != next->parent)) {
            throw std::invalid_argument("Edit Source or Detach the Composition before deleting or reparenting an inherited entity.");
        }
        auto const owner_entry = local_indices.find(origin.instance);
        auto*      owner = owner_entry == local_indices.end() ? nullptr : &staged.objects[owner_entry->second];
        if (owner == nullptr || !owner->composition) {
            throw std::invalid_argument("The Composition edit no longer belongs to an authored instance.");
        }
        auto previous_value = native_graph_json::encode_entity(*previous);
        auto next_value = native_graph_json::encode_entity(*next);
        previous_value.erase("id");
        previous_value.erase("parent");
        next_value.erase("id");
        next_value.erase("parent");
        if (origin.entity == origin.instance) {
            for (auto const* field : {"name", "position", "basis", "rotation_degrees"}) {
                previous_value.erase(field);
                next_value.erase(field);
            }
            owner->name = next->name;
            owner->parent = next->parent;
            owner->position = next->position;
            owner->local_basis = next->local_basis;
            owner->authored_rotation_degrees = next->authored_rotation_degrees;
        }
        std::vector<CompositionPropertyOverride> changes;
        collect_differences(previous_value, next_value, "", changes);
        if (std::ranges::any_of(changes, [](auto const& change) { return change.property == "/basis"; })) {
            std::erase_if(changes, [](auto const& change) { return change.property == "/rotation_degrees"; });
            auto const hint = next_value.find("rotation_degrees");
            changes.push_back({"/rotation_degrees", hint == next_value.end() ? std::nullopt : std::optional(hint->dump())});
        }
        store_override(*owner->composition, origin.path, std::move(changes));
    }
    std::erase_if(staged.objects, [&](auto const& local) { return !edited_entities.contains(local.id); });
    local_indices.clear();
    for (std::size_t index = 0; index < staged.objects.size(); ++index) {
        local_indices.emplace(staged.objects[index].id, index);
    }
    for (auto const& entity : edited.objects) {
        if (inherited_entities.contains(entity.id)) {
            continue;
        }
        if (entity.id >= first_composition_entity_id || entity.parent >= first_composition_entity_id) {
            throw std::invalid_argument("Edit Source or Detach the Composition before adding local children beneath inherited entities.");
        }
        if (auto const found = local_indices.find(entity.id); found != local_indices.end()) {
            auto& local = staged.objects[found->second];
            auto  instance = local.composition;
            local = entity;
            if (instance) {
                local.composition = std::move(instance);
            }
        } else {
            local_indices.emplace(entity.id, staged.objects.size());
            staged.objects.push_back(entity);
        }
    }
    static_cast<void>(validate_graph(staged));
    if (native_graph_json::encode(staged) == native_graph_json::encode(authored)) {
        return false;
    }
    authored = std::move(staged);
    return true;
}

bool store_composition_edits(LevelDocument& authored, ResolvedCompositionGraph const& before, LevelDocument const& edited) {
    auto       staged = authored;
    bool const graph_changed = store_composition_edits(static_cast<EntityGraph&>(staged), before, edited);
    staged.active_camera = edited.active_camera;
    staged.active_environment = edited.active_environment;
    staged.active_sun = edited.active_sun;
    for (auto* active : {&staged.active_camera, &staged.active_environment, &staged.active_sun}) {
        auto const* origin = composition_origin(before, *active);
        if (origin != nullptr && find_entity(staged, origin->instance) == nullptr) {
            *active = 0;
        }
    }
    bool const changed = graph_changed || staged.active_camera != authored.active_camera ||
                         staged.active_environment != authored.active_environment || staged.active_sun != authored.active_sun;
    if (changed) {
        authored = std::move(staged);
    }
    return changed;
}

bool revert_composition_overrides(EntityGraph& graph, assets::AssetDatabase const& database, EntityId entity) {
    auto const resolved = resolve_compositions(graph, database);
    auto const id = composition_instance(graph, resolved, entity);
    auto*      owner = find_entity(graph, id);
    if (owner == nullptr || !owner->composition) {
        throw std::invalid_argument("Select a linked Composition or one of its inherited entities.");
    }
    auto& overrides = owner->composition->overrides;
    if (entity == id) {
        bool const changed = !overrides.empty();
        overrides.clear();
        return changed;
    }
    auto const* origin = composition_origin(resolved, entity);
    return origin != nullptr && std::erase_if(overrides, [&](auto const& entry) { return entry.path == origin->path; }) != 0U;
}

namespace {
bool detach_instance(EntityGraph& graph, assets::AssetDatabase const& database, EntityId instance,
                     std::unordered_map<EntityId, EntityId>* detached_ids) {
    auto const* owner = find_entity(graph, instance);
    if (owner == nullptr || !owner->composition) {
        throw std::invalid_argument("Select the linked Composition root to detach.");
    }
    auto const                             resolved = resolve_compositions(graph, database);
    auto                                   staged = graph;
    std::unordered_map<EntityId, EntityId> remapping{{instance, instance}};
    for (auto const& origin : resolved.origins) {
        if (origin.instance == instance && origin.entity != instance) {
            remapping.emplace(origin.entity, allocate_entity_id(staged));
        }
    }
    for (auto const& entity : resolved.graph.objects) {
        auto const target = remapping.find(entity.id);
        if (target == remapping.end()) {
            continue;
        }
        auto local = entity;
        local.id = target->second;
        local.composition.reset();
        if (auto const parent = remapping.find(local.parent); parent != remapping.end()) {
            local.parent = parent->second;
        }
        if (local.id == instance) {
            *find_entity(staged, instance) = std::move(local);
        } else {
            staged.objects.push_back(std::move(local));
        }
    }
    static_cast<void>(validate_graph(staged));
    graph = std::move(staged);
    if (detached_ids != nullptr) {
        *detached_ids = std::move(remapping);
    }
    return true;
}
} // namespace

bool detach_composition_instance(EntityGraph& graph, assets::AssetDatabase const& database, EntityId instance) {
    return detach_instance(graph, database, instance, nullptr);
}

bool detach_composition_instance(LevelDocument& level, assets::AssetDatabase const& database, EntityId instance) {
    auto                                   staged = level;
    std::unordered_map<EntityId, EntityId> remapping;
    auto const                             changed = detach_instance(staged, database, instance, &remapping);
    for (auto* active : {&staged.active_camera, &staged.active_environment, &staged.active_sun}) {
        if (auto const found = remapping.find(*active); found != remapping.end()) {
            *active = found->second;
        }
    }
    level = std::move(staged);
    return changed;
}
} // namespace tajs::scene
