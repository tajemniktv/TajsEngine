#include "engine/assets/import_correspondence.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/material_properties.h"

#include <format>
#include <unordered_set>

namespace tajs::assets {
namespace {
using Json = nlohmann::json;

std::string location(AssetRecord const& record) {
    auto const path = record.folder.generic_u8string();
    auto const text = std::string(reinterpret_cast<char const*>(path.data()), path.size());
    return text.empty() ? record.name : text + "/" + record.name;
}

std::string decision(NativeImportProposal const& proposal, std::string const& key, std::string fallback = {}) {
    auto const it = proposal.decisions.find(key);
    return it == proposal.decisions.end() ? fallback : it->second;
}

Json previous_state(AssetRecord const* record) {
    if (!record || !record->import_provenance || record->import_provenance->import_state.empty()) {
        return Json::object();
    }
    auto state = Json::parse(record->import_provenance->import_state);
    if (!state.is_object()) {
        throw std::invalid_argument("Invalid import correspondence for " + record->name);
    }
    return state;
}

std::string binding_detail(MaterialProperty property, AssetTextureBinding const& binding) {
    constexpr std::array addresses{"repeat", "clamp", "mirror"};
    constexpr std::array filters{"linear", "nearest", "none"};
    auto const           role = material_property_metadata(property).name;
    auto const           encoding = role == "base_color_texture"                                     ? "sRGB RGB, linear alpha"
                                    : role == "metallic_roughness_texture"                           ? "linear G roughness, B metallic"
                                    : role == "occlusion_texture"                                    ? "linear R"
                                    : role == "emissive_texture" || role.ends_with("_color_texture") ? "sRGB RGB"
                                    : role == "normal_texture" || role == "coat_normal_texture"      ? "linear normal RGB"
                                                                                                     : "linear data";
    auto const&          t = binding.transform;
    auto const&          s = binding.sampling;
    return std::format("\n{} · {} · UV{} · scale {},{} · offset {},{} · rotation {} rad · U {} V {} · min {} mag {} mip {}", role, encoding,
                       binding.texcoord, t.scale[0], t.scale[1], t.offset[0], t.offset[1], t.rotation,
                       addresses.at(static_cast<unsigned>(binding.address_u)), addresses.at(static_cast<unsigned>(binding.address_v)),
                       filters.at(static_cast<unsigned>(s.minification)), filters.at(static_cast<unsigned>(s.magnification)),
                       filters.at(static_cast<unsigned>(s.mipmaps)));
}
} // namespace

ImportCorrespondence::ImportCorrespondence(NativeImportProposal& input, AssetDatabase const& original, AssetId group, ModelSource& model)
    : proposal(input) {
    std::map<std::string, AssetRecord const*>                       owned;
    std::map<AssetKind, std::shared_ptr<std::vector<ImportChoice>>> targets;
    for (auto kind : {AssetKind::Material, AssetKind::Texture2D}) {
        targets[kind] = std::make_shared<std::vector<ImportChoice>>();
    }
    for (auto const& record : original.records()) {
        if (record.import_provenance && record.import_provenance->group == group) {
            owned.emplace(record.source_key, &record);
            if (record.kind() == AssetKind::Scene) {
                mappings_ = previous_state(&record);
            }
        } else if (record.kind() == AssetKind::Material || record.kind() == AssetKind::Texture2D ||
                   record.kind() == AssetKind::MaterialInstance) {
            auto kind = record.kind() == AssetKind::MaterialInstance ? AssetKind::Material : record.kind();
            targets[kind]->push_back({asset_id_string(record.id), "Reference " + location(record)});
        }
    }
    std::set<std::string> incoming;
    for (auto const& image : model.images) {
        incoming.insert("texture:" + image.key);
    }
    for (auto const& material : model.material_sources) {
        if (material.surface) {
            incoming.insert("material:" + material.key);
        }
    }
    for (auto const& mesh : model.mesh_sources) {
        if (!mesh.primitives.empty()) {
            incoming.insert("mesh:" + mesh.key);
        }
    }
    std::map<std::string, std::string> aliases;
    std::set<std::string>              claimed;
    for (auto const& key : incoming) {
        auto const kind = key.starts_with("mesh:")       ? AssetKind::StaticMesh
                          : key.starts_with("material:") ? AssetKind::Material
                                                         : AssetKind::Texture2D;
        auto const row_key = "map:" + key;
        auto const previous = mappings_.value(key, std::string("owned"));
        auto       selected = decision(input, row_key, previous);
        auto const existing = owned.contains(key) ? owned.at(key) : nullptr;
        bool const uncertain =
            key.contains(":index:") && !owned.empty() && std::ranges::any_of(owned, [&](auto const& pair) {
                return pair.second->kind() == AssetKind::Scene && pair.second->import_provenance->fingerprint != input.source.fingerprint;
            });
        ImportReviewRow row{row_key, std::string(asset_kind_name(kind)) + " · " + key.substr(key.find(':') + 1), key};
        row.choices.push_back({"owned", existing ? "Update this asset" : "Create native asset"});
        if (existing && uncertain) {
            row.choices.push_back({"new", "Create separate asset"});
        }
        for (auto const& [old_key, record] : owned) {
            if (record->kind() == kind && !incoming.contains(old_key)) {
                row.choices.push_back({"match:" + asset_id_string(record->id), "Match " + location(*record)});
            }
        }
        if (!existing && previous == "owned" && row.choices.size() > 1 && !input.decisions.contains(row_key)) {
            row.detail += "\nAn earlier member disappeared. Confirm creation or match the renamed member.";
            row.blocking = true;
        }
        row.targets = targets[kind];
        if (uncertain && !input.decisions.contains(row_key) && !input.options.allow_index_matches) {
            row.detail += "\nIndex-only identity after a source change. Confirm the continuing member or choose a new target.";
            row.blocking = true;
        }
        if (selected == "new" && existing && uncertain) {
            // Reserve a fresh source key once, then remember it as a continuing correspondence.
            auto const alias = key + "/separate:" + asset_id_string(new_asset_id());
            aliases[key] = alias;
            mappings_[key] = "alias:" + alias;
        } else if (selected.starts_with("alias:") && selected == previous && owned.contains(selected.substr(6))) {
            aliases[key] = selected.substr(6);
            row.choices.push_back({selected, "Update separate asset"});
        } else if (selected == "owned") {
            mappings_.erase(key);
        } else if (row.allows(selected)) {
            if (selected.starts_with("match:")) {
                auto const* target = original.find(parse_asset_id(selected.substr(6)));
                aliases[key] = target->source_key;
            } else {
                references_[key] = parse_asset_id(selected);
            }
            mappings_[key] = selected;
        } else {
            row.blocking = true;
            row.detail += "\nMapped target is unavailable or incompatible. Select a replacement.";
        }
        auto const& native_key = aliases.contains(key) ? aliases.at(key) : key;
        if (!claimed.insert(native_key).second) {
            row.blocking = true;
            row.detail += "\nTwo members claim the same owned asset. Choose distinct targets.";
        }
        row.selected = row.blocking ? "" : selected;
        if (existing) {
            row.detail += "\nPrevious " + location(*existing) + " · " + asset_id_string(existing->id);
        }
        auto const* prior = references_.contains(key)    ? original.find(references_.at(key))
                            : owned.contains(native_key) ? owned.at(native_key)
                                                         : nullptr;
        if (prior) {
            for (auto id : original.references_to(prior->id)) {
                if (auto const* user = original.find(id)) {
                    row.detail += "\nUsed by " + location(*user);
                }
            }
        }
        rows_[native_key] = input.review.rows.size();
        input.review.rows.push_back(std::move(row));
    }
    auto remap = [&](std::string const& prefix, std::string& key) {
        if (auto it = aliases.find(prefix + key); it != aliases.end()) {
            key = it->second.substr(prefix.size());
        }
    };
    for (auto& image : model.images) {
        remap("texture:", image.key);
    }
    for (auto& material : model.material_sources) {
        remap("material:", material.key);
    }
    for (auto& mesh : model.mesh_sources) {
        remap("mesh:", mesh.key);
    }
    for (auto const& node : model.nodes) {
        auto detail =
            std::format("Parent {} · position ({:.3g}, {:.3g}, {:.3g}) m", node.parent ? model.nodes.at(*node.parent).name : "Scene",
                        node.transform._41, node.transform._42, node.transform._43);
        if (node.mesh) {
            detail += "\nMesh " + model.mesh_sources.at(*node.mesh).name;
        }
        if (node.camera) {
            detail += " · camera";
        }
        if (node.light) {
            detail += " · light";
        }
        ImportReviewRow row{"node:" + std::to_string(&node - model.nodes.data()), "Node · " + node.name, std::move(detail)};
        if (node.mesh) {
            auto const key = "mesh:" + model.mesh_sources.at(*node.mesh).key;
            if (rows_.contains(key))
                row.dependencies.push_back(input.review.rows.at(rows_.at(key)).key);
        }
        row.parent = node.parent ? "node:" + std::to_string(*node.parent) : "scene";
        input.review.rows.push_back(std::move(row));
    }
}

AssetId ImportCorrespondence::borrowed(std::string const& key) const {
    auto const it = references_.find(key);
    return it == references_.end() ? AssetId{} : it->second;
}

std::string ImportCorrespondence::state() const { return mappings_.dump(); }

void ImportCorrespondence::describe(std::string const& key, AssetRecord const& record) {
    if (!rows_.contains(key)) {
        return;
    }
    auto& row = proposal.review.rows.at(rows_.at(key));
    target_rows_.try_emplace(record.id, row.key);
    for (auto id : record.dependencies()) {
        if (auto it = target_rows_.find(id); it != target_rows_.end())
            row.dependencies.push_back(it->second);
    }
    auto const action = borrowed(key) ? "Reference only" : row.detail.contains("\nPrevious ") ? "Update" : "Create";
    row.title = std::string(action) + " · " + record.name;
    row.detail += "\n" + std::string(asset_kind_name(record.kind())) + " · " + location(record) + "\n" + asset_id_string(record.id);
    row.properties = {
        {"Type", std::string(asset_kind_name(record.kind()))}, {"Native ID", asset_id_string(record.id)}, {"Location", location(record)}};
    if (auto const* m = record.get<MaterialAsset>()) {
        auto const& s = m->surface;
        row.detail += std::format("\nBase color ({}, {}, {}) · metallic {} · roughness {} · opacity {} · {} · cutoff {} · normal scale {}",
                                  s.base_color.x, s.base_color.y, s.base_color.z, s.metallic, s.roughness, s.opacity,
                                  s.alpha_blend        ? "blend"
                                  : s.alpha_cutoff > 0 ? "mask"
                                                       : "opaque",
                                  s.alpha_cutoff, s.normal_scale);
        for (std::size_t i = 0; i < m->textures.size(); ++i) {
            auto const& b = m->textures[i];
            if (b.texture) {
                row.detail +=
                    binding_detail(static_cast<MaterialProperty>(static_cast<unsigned>(MaterialProperty::BaseColorTexture) + i), b) +
                    " · " + asset_id_string(b.texture);
            }
        }
    }
    if (auto const* t = record.get<Texture2DAsset>()) {
        row.detail += std::format("\n{} × {} px", t->extent.width, t->extent.height);
        if (key.starts_with("texture:derived:"))
            row.detail += "\nGenerated from source material inputs.";
        if (key.starts_with("texture:path:")) {
            auto file = "file:" + key.substr(13);
            if (std::get<ModelSource>(proposal.source.payload).format == ModelFormat::Pbrt &&
                (file.ends_with(":linear") || file.ends_with(":srgb"))) {
                file.resize(file.rfind(':'));
            }
            if (std::ranges::contains(proposal.review.rows, file, &ImportReviewRow::key))
                row.dependencies.push_back(file);
        }
    }
}

void ImportCorrespondence::validate_mesh(StaticMeshAsset const& mesh, std::string const& name, AssetDatabase const& staged) {
    for (auto const& primitive : mesh.primitives) {
        auto const& slot = mesh.slots.at(primitive.slot);
        auto        check = [&](AssetId id, std::string const& variant) {
            auto const* record = staged.find(id);
            if (!record) {
                throw std::invalid_argument("Missing material on " + name + " / " + slot.name);
            }
            try {
                staged.validate_authored_material_geometry(*primitive.mesh, staged.resolve_authored_material(id));
            } catch (std::exception const& error) {
                auto const message = name + " / " + slot.name + " / " + variant + " / " + record->name + " · " + error.what();
                proposal.review.rows.push_back(
                    {"invalid:" + std::to_string(proposal.review.rows.size()), "Incompatible binding · " + name, message, {}, {}, true});
            }
        };
        check(slot.material, "Default");
        for (auto const& variant : mesh.variants) {
            for (auto const& binding : variant.materials) {
                if (binding.slot == slot.identifier()) {
                    check(binding.material, variant.name);
                }
            }
        }
    }
}

ImportSlots::ImportSlots(ImportCorrespondence* plan, AssetRecord const* previous, ModelMeshSource const& entry, ModelSource const& model)
    : plan_(plan), entry_(entry), model_(model) {
    if (!plan_) {
        return;
    }
    prior_ = previous_state(previous);
    next_ = prior_;
    // Retained slots keep authored data, but only the last accepted uses
    // are eligible for automatic correspondence on the next revision.
    for (auto& slot : next_) {
        slot["active"] = false;
    }
    if (previous) {
        old_count_ = static_cast<unsigned>(previous->get<StaticMeshAsset>()->slots.size());
        unchanged_ = previous->import_provenance && previous->import_provenance->fingerprint == plan_->proposal.source.fingerprint;
    }
    for (auto i : entry.primitives) {
        auto const& mesh = *model.meshes.at(i);
        auto        digest = [](auto const& stream) {
            return hash_asset_bytes({reinterpret_cast<std::uint8_t const*>(stream.data()), stream.size() * sizeof(stream.front())});
        };
        auto& signature = signatures_[i];
        signature = digest(mesh.vertices) + digest(mesh.indices);
        ++counts_[signature];
    }
}

unsigned ImportSlots::resolve(StaticMeshAsset& mesh, std::size_t index, std::string const& key, std::string const& name, AssetId material) {
    auto&           proposal = plan_->proposal;
    auto const&     geometry = *model_.meshes.at(index);
    auto const&     signature = signatures_.at(index);
    auto const      row_key = "slot:" + entry_.key + ":" + std::to_string(geometry.source_primitive_index);
    ImportReviewRow row{row_key, "Slot · " + entry_.name + " / " + name,
                        std::format("{} · section {} · {} indices · bounds ({:.3g}, {:.3g}, {:.3g}) to ({:.3g}, {:.3g}, {:.3g}) m", key,
                                    geometry.source_primitive_index, geometry.indices.size(), geometry.min.x, geometry.min.y,
                                    geometry.min.z, geometry.max.x, geometry.max.y, geometry.max.z)};
    row.parent = "map:mesh:" + entry_.key;
    if (entry_.canonical && geometry.source_primitive_index < entry_.canonical->indexed.size()) {
        auto const& section = entry_.canonical->indexed[geometry.source_primitive_index];
        if (!section.has_normals) {
            row.detail += "\nGenerated normals and tangents.";
        } else if (!section.has_tangents) {
            row.detail += "\nGenerated tangents.";
        }
    }
    row.choices.push_back({"new", "Create new slot"});
    std::vector<unsigned>   matches;
    std::optional<unsigned> exact;
    for (unsigned i = 0; i < old_count_; ++i) {
        auto const& slot = mesh.slots[i];
        auto const& id = slot.identifier();
        if (used_.contains(id)) {
            continue;
        }
        row.choices.push_back({id, "Match " + slot.name});
        auto const old = prior_.find(id);
        if (old != prior_.end() && !old->value("active", true)) {
            continue;
        }
        auto const& previous_key = old == prior_.end() ? slot.source_key : old->value("use", slot.source_key);
        if (previous_key == key) {
            exact = i;
        }
        if (old != prior_.end() && old->value("geometry", "") == signature) {
            matches.push_back(i);
        }
    }
    std::optional<unsigned> match;
    auto const              choice = decision(proposal, row_key);
    if (!choice.empty()) {
        if (choice != "new") {
            for (unsigned i = 0; i < old_count_; ++i) {
                if (mesh.slots[i].identifier() == choice && !used_.contains(choice)) {
                    match = i;
                }
            }
            if (!match) {
                row.blocking = true;
            }
        }
    } else if (matches.size() == 1 && counts_.at(signature) == 1) {
        match = matches.front();
        row.detail += "\nMatched unique section geometry.";
    } else if (exact && (unchanged_ || (!key.contains("/primitive:") && !key.starts_with("index:")))) {
        match = exact;
        row.detail += "\nMatched source slot.";
    } else if (old_count_ && (exact || !matches.empty() || key.contains("/primitive:") || key.starts_with("index:"))) {
        row.blocking = true;
        row.detail += "\nUncertain section correspondence. Choose the continuing slot or create a new one.";
    }
    if (!match) {
        auto candidate = name;
        for (unsigned n = 2; std::ranges::contains(mesh.slots, candidate, &MaterialSlot::name); ++n) {
            candidate = name + " " + std::to_string(n);
        }
        match = static_cast<unsigned>(mesh.slots.size());
        mesh.slots.push_back({candidate, material, asset_id_string(new_asset_id()), key});
    }
    auto&      slot = mesh.slots.at(*match);
    auto const id = slot.identifier();
    used_.insert(id);
    auto const incoming = asset_id_string(material);
    auto const local = asset_id_string(slot.material);
    auto const before = prior_.value(id, Json::object());
    auto const base = before.value("material", "");
    bool       pinned = before.value("pinned", false) || local != (base.empty() ? incoming : base);
    if (*match < old_count_) {
        auto const edit_key = "assignment:" + entry_.key + ":" + id;
        auto const edit = decision(proposal, edit_key);
        if (edit == "source") {
            pinned = false;
        }
        if (edit == "local") {
            pinned = true;
        }
        auto const conflict = pinned && incoming != base && local != incoming && edit.empty();
        proposal.review.rows.push_back({edit_key,
                                        "Assignment · " + slot.name,
                                        "Previous " + (base.empty() ? "unknown" : base) + "\nLocal " + local + "\nIncoming " + incoming,
                                        {{"local", "Keep local"}, {"source", "Use source"}},
                                        conflict ? ""
                                        : pinned ? "local"
                                                 : "source",
                                        conflict,
                                        pinned && local != incoming,
                                        row_key,
                                        base.empty() ? "Unknown" : base,
                                        local,
                                        incoming});
        if (!pinned) {
            slot.material = material;
        }
    } else {
        pinned = false;
    }
    next_[id] = {{"use", key}, {"active", true}, {"geometry", signature}, {"material", incoming}, {"pinned", pinned}};
    row.selected = row.blocking ? "" : *match < old_count_ ? id : "new";
    row.detail += "\n" + slot.name + " · " + id + "\nMaterial " + asset_id_string(slot.material);
    for (auto const& variant : entry_.variants) {
        for (auto const& binding : variant.bindings) {
            if (binding.primitive == index) {
                row.detail += "\nVariant " + variant.name + " · " + model_.material_sources.at(binding.material).name;
            }
        }
    }
    proposal.review.rows.push_back(std::move(row));
    return *match;
}

std::string ImportSlots::state() const { return next_.dump(); }
} // namespace tajs::assets
