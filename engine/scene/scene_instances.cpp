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
using OriginIndex = std::unordered_map<EntityId, SceneEntityOrigin const*>;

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

EntityId projected_id(SceneEntityAddress const& address) {
    return address.path.empty() ? address.entity : member_id(address.entity, address.path);
}

SceneEntityAddress address_of(EntityId id, OriginIndex const& origins) {
    if (auto const origin = origins.find(id); origin != origins.end())
        return {origin->second->instance, origin->second->path};
    if (id >= first_inherited_entity_id)
        throw std::invalid_argument("The linked Scene member is no longer available.");
    return {id};
}

template <typename F> void visit_binding(std::string_view field, F&& visit) {
    for_each_authored_component([&](auto d) {
        if constexpr (!d.entity_fields().empty()) {
            for (auto const& [name, member] : d.entity_fields()) {
                if (field == scene_binding_field(d.field, name))
                    visit(d, member);
            }
        }
    });
}

// Required layer membership cannot exist without a target. Nullable fields
// retain their component's other values while a missing target is repaired.
bool apply_binding(EntityWorld& graph, EntityId owner, std::string_view field, EntityId target) {
    if (field == "/parent") {
        if (target)
            graph.set<ParentComponent>(owner, {target});
        return target != 0;
    }
    bool applied = false;
    visit_binding(field, [&]<class T>(AuthoredComponent<T>, auto member) {
        if constexpr (std::is_same_v<T, LayerMembershipComponent>) {
            if (!target || !graph.has<DataLayerComponent>(target) || graph.has<DataLayerComponent>(owner)) {
                graph.remove<T>(owner);
                return;
            }
            graph.set<T>(owner, {target});
        } else {
            if (!graph.has<T>(owner))
                return;
            graph.patch<T>(owner, [&](T& value) { value.*member = target; });
        }
        applied = target != 0;
    });
    return applied;
}

bool dormant_property(EntityWorld const& graph, EntityId entity, ScenePropertyOverride const& change) {
    constexpr std::string_view prefix = "/components/";
    if (!change.property.starts_with(prefix))
        return false;
    auto const end = change.property.find('/', prefix.size());
    if (end == std::string::npos)
        return false;
    auto const field = std::string_view(change.property).substr(prefix.size(), end - prefix.size());
    bool       missing = false;
    for_each_authored_component([&]<class T>(AuthoredComponent<T> d) {
        if (d.field == field)
            missing = !graph.has<T>(entity);
    });
    return missing;
}

bool binding_applied(EntityWorld const& graph, SceneBinding const& binding) {
    auto const owner = projected_id(binding.owner);
    auto const target = projected_id(binding.target);
    if (!graph.contains(owner) || !graph.contains(target))
        return false;
    if (binding.field == "/parent")
        return graph.get<ParentComponent>(owner).entity == target;
    bool applied = false;
    visit_binding(binding.field, [&]<class T>(AuthoredComponent<T>, auto member) {
        if (auto const* component = graph.try_get<T>(owner))
            applied = component->*member == target;
    });
    return applied;
}

bool needs_binding_repair(EntityWorld const& graph, SceneBinding const& binding, SceneEntityAddress const& endpoint) {
    auto const entity = projected_id(endpoint);
    if (!graph.contains(entity))
        return true;
    if (binding.field == "/parent")
        return false;
    bool incompatible = false;
    visit_binding(binding.field, [&]<class T>(AuthoredComponent<T>, auto) {
        if constexpr (std::is_same_v<T, LayerMembershipComponent>) {
            bool const layer = graph.has<DataLayerComponent>(entity);
            incompatible = (binding.owner == endpoint && layer) || (binding.target == endpoint && !layer);
        } else {
            incompatible = binding.owner == endpoint && !graph.has<T>(entity);
        }
    });
    return incompatible;
}

void resolve_bindings(EntityWorld const& authored, ResolvedSceneGraph& result) {
    if (!result.graph.scene_projection)
        return;
    OriginIndex origins;
    auto const  missing = [&](SceneEntityAddress const& address) {
        if (!std::ranges::contains(result.unresolved, address))
            result.unresolved.push_back(address);
    };
    auto const lookup = [&](SceneEntityAddress const& address) -> EntityId {
        auto const id = projected_id(address);
        if (!result.graph.contains(id)) {
            missing(address);
            return 0;
        }
        if (!address.path.empty() && origins.empty()) {
            for (auto const& origin : result.origins)
                origins.emplace(origin.entity, &origin);
        }
        if (address_of(id, origins) != address)
            throw std::invalid_argument("The linked member address collides with another Scene member.");
        return id;
    };
    for (auto const& binding : authored.bindings) {
        auto const owner = lookup(binding.owner);
        auto const target = lookup(binding.target);
        if (!owner || !apply_binding(result.graph, owner, binding.field, target)) {
            if (owner && needs_binding_repair(result.graph, binding, binding.owner))
                missing(binding.owner);
            if (target && needs_binding_repair(result.graph, binding, binding.target))
                missing(binding.target);
        }
    }
    authored.each<LinkedSceneInstance>([&](EntityId instance, LinkedSceneInstance const& link) {
        for (auto const& entry : link.overrides) {
            SceneEntityAddress const address{instance, entry.path};
            auto const               member = lookup(address);
            if (member &&
                std::ranges::any_of(entry.properties, [&](auto const& change) { return dormant_property(result.graph, member, change); }))
                missing(address);
        }
    });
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
        result.graph.bindings.clear();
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
            auto const& instance = *local.composition;
            auto const& source = asset(instance.source);
            if (!source.unresolved.empty())
                result.unresolved_sources.push_back({local.id, instance.source});
            else if (!source.unresolved_sources.empty())
                result.unresolved_sources.push_back({local.id, source.unresolved_sources.front().source});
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
        resolve_bindings(authored, result);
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

bool loses_scene_edit_targets(EntityWorld const& graph, assets::AssetDatabase const& draft, assets::AssetDatabase const& prospective) {
    auto const published = resolve_scene_instances(graph, prospective);
    if (published.unresolved.empty())
        return false;
    auto const current = resolve_scene_instances(graph, draft);
    for (auto const& address : published.unresolved) {
        if (!std::ranges::contains(current.unresolved, address))
            return true;
        // The repair list groups failures by member. An already missing
        // component cannot excuse losing another field on that same member.
        auto const member = projected_id(address);
        if (address.path.empty() || !current.graph.contains(member))
            continue;
        if (!published.graph.contains(member))
            return true;
        auto const& entries = graph.get<LinkedSceneInstance>(address.entity).overrides;
        auto const  entry = std::ranges::find(entries, address.path, &SceneEntityOverride::path);
        if (entry != entries.end() && std::ranges::any_of(entry->properties, [&](auto const& change) {
                return dormant_property(published.graph, member, change) && !dormant_property(current.graph, member, change);
            }))
            return true;
    }
    return std::ranges::any_of(graph.bindings, [&](auto const& binding) {
        return binding_applied(current.graph, binding) && !binding_applied(published.graph, binding);
    });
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
        (parent != 0U && !graph.contains(parent))) {
        throw std::invalid_argument("Place a Scene at a finite position beneath an existing entity.");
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
bool erase_property(LinkedSceneInstance& instance, Path const& path, std::string const& property) {
    auto const entry = std::ranges::find(instance.overrides, path, &SceneEntityOverride::path);
    if (entry == instance.overrides.end())
        return false;
    auto const prefix = property + '/';
    auto const removed =
        std::erase_if(entry->properties, [&](auto const& item) { return item.property == property || item.property.starts_with(prefix); });
    if (entry->properties.empty())
        instance.overrides.erase(entry);
    return removed != 0;
}

void store_bindings(EntityWorld& staged, OriginIndex const& origins, EntityRecord* previous, EntityRecord& next,
                    LinkedSceneInstance* instance = nullptr) {
    auto const owner = address_of(next.id, origins);
    auto const store = [&](std::string const& field, EntityId target) {
        std::erase_if(staged.bindings, [&](auto const& binding) { return binding.owner == owner && binding.field == field; });
        if (target && (instance || target >= first_inherited_entity_id))
            staged.bindings.push_back({owner, field, address_of(target, origins)});
    };
    if (!instance) {
        if (!previous || previous->parent != next.parent)
            store("/parent", next.parent);
        // Keep the child beneath the placement even while its exact parent is
        // missing. This also keeps local descendants in group duplication.
        if (next.parent >= first_inherited_entity_id)
            next.parent = address_of(next.parent, origins).entity;
    }
    for_each_authored_component([&]<class T>(AuthoredComponent<T> d) {
        if constexpr (!d.entity_fields().empty()) {
            auto& current = next.components.*d.member;
            auto* prior = previous ? &(previous->components.*d.member) : nullptr;
            for (auto const& [name, member] : d.entity_fields()) {
                auto const old = prior && *prior ? (**prior).*member : 0U;
                auto const target = current ? (*current).*member : 0U;
                bool const changed = old != target || (prior && *prior && !current);
                if (changed) {
                    auto const field = scene_binding_field(d.field, name);
                    store(field, target);
                    if (instance && target) {
                        auto const property = std::is_same_v<T, LayerMembershipComponent> ? std::format("/components/{}", d.field) : field;
                        erase_property(*instance, owner.path, property);
                    }
                }
                // The binding alone owns an assigned field. Diff the unbound
                // components, preserving all other locally authored values.
                if (!target || (!instance && target < first_inherited_entity_id) || (instance && !changed))
                    continue;
                if constexpr (std::is_same_v<T, LayerMembershipComponent>) {
                    current.reset();
                    if (prior)
                        prior->reset();
                } else {
                    (*current).*member = 0;
                    if (prior && *prior)
                        (**prior).*member = 0;
                }
            }
        }
    });
}

Json override_input(EntityRecord const& record) {
    auto value = native_graph_json::encode_entity(record);
    value.erase("id");
    value.erase("parent");
    return value;
}
} // namespace

bool store_scene_edits(EntityWorld& authored, ResolvedSceneGraph const& before, EntityWorld const& edited) {
    static_cast<void>(validate_graph(edited));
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
        auto prior = *previous;
        auto current = *next;
        store_bindings(staged, inherited_entities, &prior, current, &*owner->composition);
        auto                               previous_value = override_input(prior);
        auto                               next_value = override_input(current);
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
    std::optional<EntityWorld> promoted;
    for (auto const& entity : edited_records) {
        if (inherited_entities.contains(entity.id)) {
            continue;
        }
        if (entity.id >= first_inherited_entity_id) {
            throw std::invalid_argument("Cannot create an inherited entity in the containing Scene.");
        }
        auto local = entity;
        // Deleting a placement promotes its children. The expanded graph still
        // contains the inherited ancestors which will disappear on publication.
        auto const removed_parent = [&](EntityId parent) {
            auto const origin = inherited_entities.find(parent);
            return origin != inherited_entities.end() && removed_instances.contains(origin->second->instance);
        };
        if (removed_parent(local.parent)) {
            if (!promoted)
                promoted = edited;
            auto parent = local.parent;
            while (removed_parent(parent))
                parent = promoted->get<ParentComponent>(parent).entity;
            reparent(*promoted, local.id, parent);
            local = promoted->record(local.id);
        }
        auto prior = find_entity(before.graph, entity.id);
        store_bindings(staged, inherited_entities, prior ? &*prior : nullptr, local);
        if (staged.contains(entity.id)) {
            if (auto const* instance = staged.try_get<LinkedSceneInstance>(entity.id)) {
                local.composition = *instance;
            }
            staged.replace(std::move(local));
        } else {
            staged.insert(std::move(local));
        }
    }
    if (std::ranges::any_of(staged.bindings, [&](auto const& binding) { return removed_instances.contains(binding.target.entity); }))
        throw std::invalid_argument("Clear or reassign links to this placement before removing it.");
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
    staged.foliage = edited.foliage;
    std::erase_if(staged.foliage, [&](auto const& instance) {
        return instance.id >= first_inherited_entity_id || !geometry_component(staged, instance.terrain);
    });
    for (auto* active : {&staged.active_camera, &staged.active_environment}) {
        auto const* origin = scene_origin(before, *active);
        if ((origin != nullptr && !staged.contains(origin->instance)) || (before.graph.contains(*active) && !edited.contains(*active))) {
            *active = 0;
        }
    }
    bool const changed = graph_changed || staged.active_camera != authored.active_camera ||
                         staged.active_environment != authored.active_environment || staged.foliage != authored.foliage;
    if (changed) {
        authored = std::move(staged);
    }
    return changed;
}

bool revert_scene_overrides(EntityWorld& graph, assets::AssetDatabase const& database, EntityId entity, std::string_view property) {
    auto const  resolved = resolve_scene_instances(graph, database);
    auto const  id = scene_instance(graph, resolved, entity);
    auto const* current = graph.try_get<LinkedSceneInstance>(id);
    if (!current) {
        throw std::invalid_argument("Select a linked Scene or one of its inherited entities.");
    }
    auto        staged = graph;
    auto        instance = *current;
    auto const* origin = scene_origin(resolved, entity);
    auto const  prefix = std::string(property) + '/';
    bool        changed = std::erase_if(staged.bindings, [&](auto const& binding) {
                       return binding.owner.entity == id && !binding.owner.path.empty() &&
                              (!origin || origin->path == binding.owner.path) &&
                              (property.empty() || binding.field == property || binding.field.starts_with(prefix));
                          }) != 0;
    if (entity == id) {
        if (!property.empty())
            throw std::invalid_argument("Select the inherited member to revert an individual override.");
        changed |= !instance.overrides.empty();
        instance.overrides.clear();
    } else if (origin && !property.empty()) {
        changed |= erase_property(instance, origin->path, std::string(property));
        if (property == "/basis") {
            changed |= erase_property(instance, origin->path, "/rotation_degrees");
            changed |= erase_property(instance, origin->path, "/scale");
        }
    } else if (origin) {
        changed |= std::erase_if(instance.overrides, [&](auto const& entry) { return entry.path == origin->path; }) != 0U;
    }
    if (changed) {
        staged.set<LinkedSceneInstance>(id, std::move(instance));
        static_cast<void>(resolve_scene_instances(staged, database));
        graph = std::move(staged);
    }
    return changed;
}

bool repair_scene_member(EntityWorld& graph, assets::AssetDatabase const& database, SceneEntityAddress const& missing,
                         EntityId replacement) {
    auto const before = resolve_scene_instances(graph, database);
    if (!std::ranges::contains(before.unresolved, missing))
        throw std::invalid_argument("This linked Scene edit no longer needs repair.");
    auto const* origin = scene_origin(before, replacement);
    if (replacement && (!origin || origin->instance != missing.entity || origin->path == missing.path))
        throw std::invalid_argument("Choose a different member of the same placement.");
    auto       staged = graph;
    auto const id = projected_id(missing);
    bool const absent = !before.graph.contains(id);
    auto       instance = graph.get<LinkedSceneInstance>(missing.entity);
    auto const entry = std::ranges::find(instance.overrides, missing.path, &SceneEntityOverride::path);
    if (entry != instance.overrides.end()) {
        std::vector<ScenePropertyOverride> changes;
        std::erase_if(entry->properties, [&](auto const& property) {
            if (!absent && !dormant_property(before.graph, id, property))
                return false;
            changes.push_back(property);
            return true;
        });
        if (entry->properties.empty())
            instance.overrides.erase(entry);
        if (origin && !changes.empty()) {
            auto const destination = std::ranges::find(instance.overrides, origin->path, &SceneEntityOverride::path);
            if (destination != instance.overrides.end()) {
                for (auto const& change : changes) {
                    for (auto const& existing : destination->properties) {
                        if (change.property == existing.property || change.property.starts_with(existing.property + '/') ||
                            existing.property.starts_with(change.property + '/'))
                            throw std::invalid_argument("The replacement member already overrides this property.");
                    }
                }
            }
            store_override(instance, origin->path, std::move(changes));
        }
        staged.set<LinkedSceneInstance>(missing.entity, std::move(instance));
    }
    staged.bindings.clear();
    for (auto binding : graph.bindings) {
        if ((binding.owner == missing || binding.target == missing) && needs_binding_repair(before.graph, binding, missing)) {
            if (!origin)
                continue;
            if (binding.owner == missing)
                binding.owner.path = origin->path;
            if (binding.target == missing)
                binding.target.path = origin->path;
        }
        staged.bindings.push_back(std::move(binding));
    }
    auto const after = resolve_scene_instances(staged, database);
    if (std::ranges::any_of(after.unresolved, [&](auto const& address) {
            return address == missing || (origin && projected_id(address) == replacement) ||
                   !std::ranges::contains(before.unresolved, address);
        }))
        throw std::invalid_argument("The replacement member cannot satisfy this Scene binding.");
    graph = std::move(staged);
    return true;
}

namespace {
std::unordered_map<EntityId, EntityId> detach_instance(EntityWorld& graph, assets::AssetDatabase const& database, EntityId instance,
                                                       ResolvedSceneGraph const&            resolved,
                                                       std::vector<TerrainFoliageInstance>* detached_foliage = nullptr) {
    auto const* owner = graph.try_get<LinkedSceneInstance>(instance);
    if (owner == nullptr) {
        throw std::invalid_argument("Select the linked Scene root to detach.");
    }
    if (std::ranges::contains(resolved.unresolved, instance, &SceneEntityAddress::entity))
        throw std::invalid_argument("Repair or discard missing member edits before detaching this Scene.");
    auto const conflict = std::ranges::find(resolved.unresolved_sources, instance, &UnresolvedSceneSource::instance);
    if (conflict != resolved.unresolved_sources.end())
        throw std::invalid_argument(std::format("Repair missing member edits in the source Scene '{}' before detaching this placement.",
                                                database.find(conflict->source)->name));
    auto                                   staged = graph;
    std::unordered_map<EntityId, EntityId> remapping{{instance, instance}};
    for (auto const& origin : resolved.origins) {
        if (origin.instance == instance) {
            remapping.emplace(origin.entity, allocate_entity_id(staged));
        }
    }
    staged.remove<LinkedSceneInstance>(instance);
    for (auto const& entity : resolved.graph.records()) {
        auto const target = remapping.find(entity.id);
        if (target == remapping.end() || entity.id == instance) {
            continue;
        }
        auto local = entity;
        local.id = target->second;
        remap_component_entities(local.components, remapping);
        local.composition.reset();
        if (auto const parent = remapping.find(local.parent); parent != remapping.end()) {
            local.parent = parent->second;
        }
        staged.insert(std::move(local));
    }
    auto const localize = [&](SceneEntityAddress& address) {
        if (address.entity != instance || address.path.empty())
            return;
        auto const  id = projected_id(address);
        auto const* origin = scene_origin(resolved, id);
        if (!origin || origin->instance != instance || origin->path != address.path)
            throw std::invalid_argument("Cannot verify a binding into the detached Scene.");
        address = {remapping.at(id)};
    };
    staged.bindings.clear();
    std::vector<SceneBinding> affected;
    for (auto binding : graph.bindings) {
        bool const touches_instance = binding.owner.entity == instance || binding.target.entity == instance;
        if (touches_instance && !binding_applied(resolved.graph, binding))
            throw std::invalid_argument("Repair unresolved connections before detaching this Scene.");
        localize(binding.owner);
        localize(binding.target);
        if (touches_instance)
            affected.push_back(binding);
        if (binding.owner.path.empty() && binding.target.path.empty()) {
            if (!apply_binding(staged, binding.owner.entity, binding.field, binding.target.entity))
                throw std::invalid_argument("Cannot remap a detached Scene binding.");
            continue;
        }
        if (binding.owner.path.empty() && binding.field != "/parent")
            apply_binding(staged, binding.owner.entity, binding.field, 0);
        staged.bindings.push_back(std::move(binding));
    }
    auto const rebuilt = resolve_scene_instances(staged, database);
    for (auto const& binding : affected) {
        if (!binding_applied(rebuilt.graph, binding))
            throw std::invalid_argument("A connection would change its target after Detach.");
    }
    if (detached_foliage) {
        for (auto foliage : resolved.foliage) {
            if (auto const terrain = remapping.find(foliage.terrain); terrain != remapping.end()) {
                foliage.id = allocate_entity_id(staged);
                foliage.terrain = terrain->second;
                detached_foliage->push_back(foliage);
            }
        }
    }
    graph = std::move(staged);
    return remapping;
}

std::unordered_map<EntityId, EntityId> detach_document(SceneDocument& level, assets::AssetDatabase const& database, EntityId instance,
                                                       ResolvedSceneGraph const& resolved) {
    auto staged = level;
    auto remapping = detach_instance(staged, database, instance, resolved, &staged.foliage);
    for (auto* active : {&staged.active_camera, &staged.active_environment}) {
        if (auto const found = remapping.find(*active); found != remapping.end()) {
            *active = found->second;
        }
    }
    level = std::move(staged);
    return remapping;
}
} // namespace

bool detach_scene_instance(EntityWorld& graph, assets::AssetDatabase const& database, EntityId instance) {
    detach_instance(graph, database, instance, resolve_scene_instances(graph, database));
    return true;
}

bool detach_scene_instance(SceneDocument& level, assets::AssetDatabase const& database, EntityId instance) {
    detach_document(level, database, instance, resolve_scene_instances(level, database));
    return true;
}

std::vector<std::pair<assets::AssetId, SceneDocument>> detach_scene_instance(assets::AssetDatabase const& database, assets::AssetId scene,
                                                                             EntityId instance) {
    auto const* record = database.find(scene);
    auto const* source = record ? record->get<assets::SceneAsset>() : nullptr;
    if (!source)
        throw std::invalid_argument("The Scene to detach is no longer available.");
    auto        document = source->graph;
    auto const  original = resolve_scene_instances(document, database);
    auto const  remapping = detach_document(document, database, instance, original);
    OriginIndex members;
    for (auto const& member : original.origins) {
        if (member.instance == instance)
            members.emplace(member.entity, &member);
    }
    std::vector<std::pair<assets::AssetId, SceneDocument>> edits;
    edits.emplace_back(scene, std::move(document));

    // In a containing Scene, replace only the suffix that passed through the
    // detached placement. An override of its root still addresses the same ID.
    auto const rewrite = [&](Path& path) {
        auto const placement = std::ranges::find(path, SceneEntityKey{scene, instance});
        if (placement == path.end() || std::next(placement) == path.end())
            return false;
        auto const suffix = Path(std::next(placement), path.end());
        auto const id = member_id(instance, suffix);
        auto const local = remapping.find(id);
        auto const member = members.find(id);
        if (local == remapping.end() || member == members.end() || member->second->path != suffix)
            throw std::invalid_argument("Repair missing references in containing Scenes before detaching this placement.");
        placement->entity = local->second;
        path.erase(std::next(placement), path.end());
        return true;
    };

    std::vector<assets::AssetId>                             pending{scene};
    std::unordered_set<assets::AssetId, assets::AssetIdHash> seen{scene};
    for (std::size_t index = 0; index < pending.size(); ++index) {
        for (auto id : database.references_to(pending[index])) {
            if (!seen.insert(id).second)
                continue;
            auto const* dependent = database.find(id);
            if (!dependent || dependent->kind() != assets::AssetKind::Scene)
                continue;
            pending.push_back(id);
            auto const& before = dependent->get<assets::SceneAsset>()->graph;
            auto        draft = before;
            bool        changed = false;
            before.each<LinkedSceneInstance>([&](EntityId root, LinkedSceneInstance const& link) {
                auto next = link;
                bool edited = false;
                for (auto& entry : next.overrides)
                    edited |= rewrite(entry.path);
                if (edited) {
                    draft.set<LinkedSceneInstance>(root, std::move(next));
                    changed = true;
                }
            });
            for (auto& binding : draft.bindings) {
                changed |= rewrite(binding.owner.path);
                changed |= rewrite(binding.target.path);
            }
            if (draft.active_camera >= first_inherited_entity_id || draft.active_environment >= first_inherited_entity_id) {
                auto const resolved = resolve_scene_instances(before, database);
                for (auto* active : {&draft.active_camera, &draft.active_environment}) {
                    if (*active < first_inherited_entity_id)
                        continue;
                    auto const* origin = scene_origin(resolved, *active);
                    if (!origin)
                        throw std::invalid_argument("Repair the containing Scene's active camera or environment before detaching.");
                    auto path = origin->path;
                    if (rewrite(path)) {
                        *active = member_id(origin->instance, path);
                        changed = true;
                    }
                }
            }
            if (changed)
                edits.emplace_back(id, std::move(draft));
        }
    }
    return edits;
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
    for (auto const selector : {&SceneDocument::active_camera, &SceneDocument::active_environment}) {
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
