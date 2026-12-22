#include "engine/assets/import_material.h"

#include "engine/assets/import_material_codec.h"

#include <set>

namespace tajs::assets {
namespace {
using Json = nlohmann::json;

MaterialAsset apply_parameters(MaterialAsset const& incoming, Json const& parameters) {
    auto merged = read_import_parameters(parameters);
    // Bulk medium data belongs to source conversion, outside the editable parameter schema.
    merged.surface.medium_inside_spectrum = incoming.surface.medium_inside_spectrum;
    merged.surface.medium_outside_spectrum = incoming.surface.medium_outside_spectrum;
    merged.surface.medium_inside_density = incoming.surface.medium_inside_density;
    merged.surface.medium_outside_density = incoming.surface.medium_outside_density;
    return merged;
}

Json channel_recipe(Json recipe) {
    recipe.erase("compression");
    return recipe;
}

struct MaterialMerge {
    ImportReview&          review;
    ImportDecisions const& decisions;
    std::string            prefix;
    std::set<std::string>  pins;

    Json field(std::string const& name, Json const* base, Json const& local, Json const& source) {
        auto const key = prefix + name;
        auto const choice = decisions.find(key);
        bool const pinned = pins.contains(name);
        if (!pinned && choice == decisions.end() && base && base->is_object() && local.is_object() && source.is_object() &&
            !name.ends_with(".metallic_roughness")) {
            auto result = source;
            for (auto& [part, value] : result.items()) {
                // A regenerated source UV channel describes the source image.
                // Keep the chart chosen for an explicitly substituted image.
                if (part == "texcoord" && local.at("texture") != base->at("texture") && local.at("texture") != source.at("texture")) {
                    value = local.at(part);
                } else if (part == "metallic_roughness" && value.is_object() && base->at(part).is_object() && local.at(part).is_object()) {
                    // Channels, image and mapping form one expression. Its product format
                    // is independent and must not claim future source channel changes.
                    auto const  recipe_name = name + "." + part;
                    auto const& prior = base->at(part);
                    auto const& current = local.at(part);
                    auto const  prior_recipe = channel_recipe(prior);
                    auto const  prior_format = prior.value("compression", Json{});
                    auto        merged = field(recipe_name, &prior_recipe, channel_recipe(current), channel_recipe(value));
                    auto        format = field(recipe_name + ".compression", &prior_format, current.value("compression", Json{}),
                                               value.value("compression", Json{}));
                    if (!format.is_null())
                        merged["compression"] = std::move(format);
                    value = std::move(merged);
                } else {
                    value = field(name + "." + part, &base->at(part), local.at(part), value);
                }
            }
            return result;
        }
        bool const differing = local != source;
        bool const edited = pinned || !base || local != *base;
        bool const changed = !base || source != *base;
        bool const conflict = differing && edited && changed;
        if (!pinned && !differing && !changed && choice == decisions.end()) {
            return source;
        }
        auto selected = choice == decisions.end() ? std::string{} : choice->second;
        if (selected != "local" && selected != "source") {
            selected.clear();
        }
        bool const keep = selected == "local" || (selected.empty() && edited);
        if (selected == "local") {
            pins.insert(name);
        } else if (selected == "source") {
            std::erase_if(pins, [&](auto const& pin) { return pin == name || pin.starts_with(name + "."); });
        }
        if (base || differing || pinned || choice != decisions.end()) {
            auto const status = !base                             ? "Unknown previous source"
                                : conflict                        ? "Conflict"
                                : pinned || (edited && differing) ? "Override"
                                                                  : "Update";
            review.rows.push_back(
                {.key = key,
                 .title = std::string(status) + " · " + key.substr(6),
                 .detail = "Previous " + (base ? base->dump() : "unknown") + ", local " + local.dump() + ", source " + source.dump(),
                 .choices = {{"local", "Keep local"}, {"source", "Use source"}},
                 .selected = selected.empty() && !conflict ? (keep ? "local" : "source") : selected,
                 .blocking = conflict && selected.empty(),
                 .warning = conflict,
                 .previous = base ? base->dump() : "Unknown",
                 .local = local.dump(),
                 .incoming = source.dump()});
        }
        return keep ? local : source;
    }
};
} // namespace

std::optional<std::string> edit_import_material(AssetRecord const& record, MaterialAsset& replacement, std::string_view property,
                                                bool reset) {
    if (!record.import_provenance || record.import_provenance->import_state.empty()) {
        return {};
    }
    auto              state = Json::parse(record.import_provenance->import_state);
    auto              pins = state.at("pins").get<std::set<std::string>>();
    std::string const name(property);
    if (reset) {
        auto const& base = state.at("parameters");
        if (!base.contains(name)) {
            throw std::invalid_argument("No accepted source value for " + name + ". Repair the source and reimport.");
        }
        auto parameters = material_import_parameters(replacement);
        parameters[name] = base.at(name);
        replacement = apply_parameters(replacement, parameters);
        std::erase_if(pins, [&](auto const& pin) { return pin == name || pin.starts_with(name + "."); });
    } else {
        auto const before = material_import_parameters(*record.get<MaterialAsset>()).at(name);
        auto const after = material_import_parameters(replacement).at(name);
        if (!before.is_object() || !after.is_object() || before == after) {
            pins.insert(name);
        } else {
            // A sampler edit should not claim ownership of the source image.
            for (auto const& [part, value] : after.items()) {
                if (before.at(part) != value) {
                    if (part == "metallic_roughness" && value.is_object() && before.at(part).is_object()) {
                        auto const key = name + "." + part;
                        if (channel_recipe(value) != channel_recipe(before.at(part)))
                            pins.insert(key);
                        if (value.contains("compression"))
                            pins.insert(key + ".compression");
                        else
                            pins.erase(key + ".compression");
                    } else if (value.is_object() && before.at(part).is_object()) {
                        for (auto const& [child, setting] : value.items()) {
                            if (before.at(part).at(child) != setting) {
                                pins.insert(name + "." + part + "." + child);
                            }
                        }
                    } else {
                        pins.insert(name + "." + part);
                    }
                }
            }
        }
    }
    state["pins"] = pins;
    return state.dump();
}

MaterialAsset merge_import_material(AssetRecord const* old, MaterialAsset incoming, ImportProvenance& output, ImportReview& review,
                                    ImportDecisions const& decisions, std::span<std::string const> missing_bindings,
                                    std::string_view source_key) {
    auto const*   previous = old ? old->get<MaterialAsset>() : nullptr;
    auto const    local = previous ? material_import_parameters(*previous) : Json::object();
    auto          source = material_import_parameters(incoming);
    auto          result = source;
    Json          base = Json::object();
    MaterialMerge merge{review, decisions, "field:" + (source_key.empty() && old ? old->source_key : std::string(source_key)) + ":", {}};
    if (previous && old->import_provenance && !old->import_provenance->import_state.empty()) {
        auto const state = Json::parse(old->import_provenance->import_state);
        base = state.at("parameters");
        merge.pins = state.at("pins").get<std::set<std::string>>();
    }
    bool const incomplete = std::ranges::contains(missing_bindings, "*");
    for (auto& [name, value] : result.items()) {
        auto const* prior = base.contains(name) ? &base.at(name) : nullptr;
        if (std::ranges::contains(missing_bindings, name) || (incomplete && (value.is_null() || value.is_object()))) {
            // Omission is not a source clear. Preserve evidence only if the
            // binding was observed on an earlier accepted import.
            if (prior) {
                source[name] = *prior;
            } else {
                source.erase(name);
            }
            bool const saved = previous && !local.at(name).is_null();
            if (previous) {
                value = local.at(name);
            }
            if (incomplete && !saved && value.is_null() && (!prior || prior->is_null()) && !std::ranges::contains(missing_bindings, name)) {
                continue;
            }
            auto const      key = merge.prefix + name;
            bool const      retain = decisions.contains(key) && decisions.at(key) == "local";
            ImportReviewRow row{.key = key,
                                .title = "Missing image · " + key.substr(6),
                                .detail = saved ? "Keep the saved binding and repair the source image."
                                                : "Image omitted. Repair the source before filling this binding.",
                                .warning = true};
            if (saved) {
                row.choices = {{"local", "Keep saved binding"}};
                row.selected = retain ? "local" : "";
                row.blocking = !retain;
            }
            review.rows.push_back(std::move(row));
        } else if (previous) {
            value = merge.field(name, prior, local.at(name), source.at(name));
        }
    }
    output.import_state = Json{{"parameters", source}, {"pins", merge.pins}}.dump();
    if (!previous) {
        return incoming;
    }
    return apply_parameters(incoming, result);
}
} // namespace tajs::assets
