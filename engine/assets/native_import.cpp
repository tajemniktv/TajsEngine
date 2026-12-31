#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/native_import.h"
#include "engine/assets/texture_product.h"
#include "engine/assets/derived_data.h"
#include "engine/assets/import_correspondence.h"
#include "engine/assets/import_material.h"
#include "engine/assets/import_material_codec.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/obj.h"
#include "engine/assets/fbx.h"
#include "engine/assets/pbrt.h"
#include "engine/assets/blend.h"
#include "engine/platform/dds_image.h"

#include "engine/platform/atomic_file.h"
#include "engine/platform/import_scratch.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/pfm_image.h"
#include "engine/platform/image.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/assets/material_edit.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/entity_graph/native_graph_json.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <windows.h>

namespace tajs::assets {
void include_texture_usage(TextureGroup& group, SurfaceMaterial const& material, std::size_t slot) {
    auto const property = static_cast<MaterialProperty>(static_cast<unsigned>(MaterialProperty::BaseColorTexture) + slot);
    auto       use = TextureGroup::Preserve;
    switch (property) {
        case MaterialProperty::BaseColorTexture:
            use = material.alpha_blend || material.alpha_cutoff > 0.F ? TextureGroup::AlphaColor : TextureGroup::Color;
            break;
        case MaterialProperty::EmissiveTexture:
        case MaterialProperty::SpecularColorTexture:
        case MaterialProperty::SheenColorTexture:
            use = TextureGroup::Color;
            break;
        case MaterialProperty::NormalTexture:
        case MaterialProperty::CoatNormalTexture:
            use = TextureGroup::Normal;
            break;
        case MaterialProperty::MetallicRoughnessTexture:
            use = TextureGroup::MetallicRoughness;
            break;
        case MaterialProperty::OcclusionTexture:
            use = TextureGroup::Occlusion;
            break;
        case MaterialProperty::CoatTexture:
        case MaterialProperty::CoatRoughnessTexture:
            use = TextureGroup::Masks;
            break;
        default:
            break;
    }
    using enum TextureGroup;
    if (group == Unused || group == use)
        group = use;
    else if (group == Preserve || use == Preserve || group == Normal || use == Normal)
        group = Preserve;
    else if (group == AlphaColor || use == AlphaColor)
        group = group == Color || use == Color ? AlphaColor : Preserve;
    else
        group = Mixed;
}

namespace {
constexpr std::array compression_values{"none", "bc1", "bc3", "bc5", "bc7", "bc4", "bc5_metallic_roughness"};
constexpr std::array compression_labels{"Uncompressed", "BC1", "BC3", "BC5 XY", "BC7", "BC4 R", "BC5 G/B"};

bool supports_blocks(Texture2DAsset const& texture, bool automatic) {
    if (!texture.image || platform::is_hdr_image(texture.image->bytes()))
        return false;
    auto [w, h] = platform::texture_image_dimensions(texture.image->bytes());
    if (w % 4 || h % 4 || (automatic && (w < 16 || h < 16)))
        return false;
    while (texture.max_dimension && std::max(w, h) > texture.max_dimension) {
        w = std::max(1U, w / 2);
        h = std::max(1U, h / 2);
    }
    return w % 4 == 0 && h % 4 == 0;
}

bool positive_hemisphere(std::shared_ptr<ImageAsset const> const& source) {
    // Review decisions reuse immutable images. Keep only the classification.
    static std::mutex                                                         mutex;
    static std::map<std::weak_ptr<ImageAsset const>, bool, std::owner_less<>> known;
    {
        std::scoped_lock lock(mutex);
        if (auto it = known.find(source); it != known.end())
            return it->second;
    }
    auto const       image = decoded_texture(source->bytes());
    bool const       positive = !has_negative_normal_z(image);
    std::scoped_lock lock(mutex);
    if (known.size() % 256 == 0)
        std::erase_if(known, [](auto const& entry) { return entry.first.expired(); });
    known.emplace(source, positive);
    return positive;
}

bool compatible_compression(Texture2DAsset const& texture, TextureCompression codec) {
    using enum TextureCompression;
    using enum TextureGroup;
    if (requires_linear_slot(codec) && texture.color_space == TextureColorSpace::SRgb)
        return false;
    switch (codec) {
        case BC1:
            return texture.group == Color || texture.group == Unused;
        case BC4:
            return texture.group == Occlusion || texture.group == Unused;
        case BC5:
            return texture.group == Normal || texture.group == Unused;
        case BC5MetallicRoughness:
            return texture.group == MetallicRoughness || texture.group == Unused;
        default:
            return true;
    }
}
} // namespace

TextureCompression NormalSelection::choose() const {
    using enum TextureCompression;
    auto const valid = [](double degrees) { return std::isfinite(degrees) && degrees >= 0 && degrees <= 180; };
    if (!valid(limit_degrees) || !valid(bc5.worst_degrees) || !valid(bc7.worst_degrees) || !xyz_bytes || !block_bytes) {
        throw std::invalid_argument("Normal comparison needs finite angles from 0 to 180 degrees and nonempty products.");
    }
    if (block_bytes >= xyz_bytes)
        return None;
    bool const xy = !negative_source && !bc5.sign_changes && bc5.worst_degrees <= limit_degrees;
    bool const xyz = !bc7.sign_changes && bc7.worst_degrees <= limit_degrees;
    if (xy && (!xyz || bc5.worst_degrees <= bc7.worst_degrees))
        return BC5;
    return xyz ? BC7 : None;
}

void set_normal_error_limit(Texture2DAsset& texture, double degrees) {
    if (!texture.normal_selection)
        throw std::invalid_argument("Choose Auto normal error before editing the angle limit.");
    auto review = *texture.normal_selection;
    review.limit_degrees = degrees;
    texture.compression = review.choose();
    texture.normal_selection = review;
}

std::string_view normal_selection_exclusion(Texture2DAsset const& texture) {
    if (texture.group != TextureGroup::Normal)
        return "Requires a dedicated normal texture.";
    if (texture.color_space == TextureColorSpace::SRgb)
        return "Normal comparison requires linear data.";
    if (!texture.image || platform::is_hdr_image(texture.image->bytes()))
        return "Requires a linear XYZ image.";
    if (platform::is_dds_image(texture.image->bytes()) && platform::dds_image_info(texture.image->bytes()).channels < 3)
        return "DDS has no stored Z channel.";
    if (!supports_blocks(texture, false))
        return "Dimensions do not support block compression.";
    return {};
}

void apply_texture_import_policy(Texture2DAsset& texture, TextureGroup group) {
    texture.group = group;
    if (texture.compression_override)
        return;
    if (texture.normal_selection) {
        if (normal_selection_exclusion(texture).empty()) {
            auto const review = measure_normal_products(texture, texture.normal_selection->limit_degrees);
            texture.compression = review.choose();
            texture.normal_selection = review;
            return;
        }
        texture.normal_selection.reset();
    }
    texture.compression = TextureCompression::None;
    // Two-channel DDS has no signed Z sample. Only a normal binding
    // establishes that the RG channels describe a tangent direction.
    if (group == TextureGroup::Normal && texture.color_space != TextureColorSpace::SRgb && texture.image &&
        platform::is_dds_image(texture.image->bytes()) && platform::dds_image_info(texture.image->bytes()).channels == 2 &&
        supports_blocks(texture, false)) {
        texture.compression = TextureCompression::BC5;
        return;
    }
    if (!supports_blocks(texture, true))
        return;
    if (group == TextureGroup::Normal && texture.color_space != TextureColorSpace::SRgb) {
        // BC5 reconstructs positive Z. Check the original RGBA8 codes before
        // filtering can hide a negative direction in a capped product.
        if (positive_hemisphere(texture.image))
            texture.compression = TextureCompression::BC5;
    } else if (group == TextureGroup::Occlusion && texture.color_space != TextureColorSpace::SRgb)
        texture.compression = TextureCompression::BC4;
    else if (group == TextureGroup::MetallicRoughness && texture.color_space != TextureColorSpace::SRgb)
        texture.compression = TextureCompression::BC5MetallicRoughness;
    else if (group == TextureGroup::AlphaColor)
        texture.compression = TextureCompression::BC3;
    else if (group == TextureGroup::Color || group == TextureGroup::Masks || group == TextureGroup::Mixed)
        texture.compression = TextureCompression::BC7;
}

std::string_view texture_compression_value(Texture2DAsset const& texture) {
    if (texture.normal_selection)
        return "normal_error";
    return texture.compression_override ? compression_values.at(static_cast<unsigned>(texture.compression)) : "automatic";
}

std::string_view texture_compression_label(TextureCompression compression) {
    return compression_labels.at(static_cast<unsigned>(compression));
}

void set_texture_compression(Texture2DAsset& texture, std::string_view value) {
    if (value == "normal_error") {
        if (auto const reason = normal_selection_exclusion(texture); !reason.empty()) {
            throw std::invalid_argument(std::string(reason));
        }
        auto next = texture;
        next.compression_override = false;
        if (!next.normal_selection)
            next.normal_selection.emplace();
        apply_texture_import_policy(next, next.group);
        texture = std::move(next);
        return;
    }
    if (value == "automatic") {
        texture.normal_selection.reset();
        texture.compression_override = false;
        apply_texture_import_policy(texture, texture.group);
        return;
    }
    auto const found = std::ranges::find(compression_values, value);
    if (found == compression_values.end())
        throw std::invalid_argument("Unknown texture compression.");
    auto const codec = static_cast<TextureCompression>(found - compression_values.begin());
    if (codec != TextureCompression::None && (!supports_blocks(texture, false) || !compatible_compression(texture, codec)))
        throw std::invalid_argument("Compression is incompatible with the texture dimensions, color space or channel use.");
    texture.normal_selection.reset();
    texture.compression_override = true;
    texture.compression = codec;
}

std::vector<TextureCompressionChoice> texture_compression_choices(Texture2DAsset const& texture) {
    auto automatic = texture;
    set_texture_compression(automatic, "automatic");
    std::vector<TextureCompressionChoice> choices{
        {"automatic", std::format("Auto ({})", texture_compression_label(automatic.compression))}};
    if (normal_selection_exclusion(texture).empty()) {
        choices.push_back({"normal_error", "Auto · normal error"});
    }
    bool const blocks = supports_blocks(texture, false);
    for (unsigned i = 0; i < compression_values.size(); ++i) {
        auto const codec = static_cast<TextureCompression>(i);
        if (codec == TextureCompression::None || (blocks && compatible_compression(texture, codec)))
            choices.push_back({compression_values[i], compression_labels[i]});
    }
    return choices;
}

namespace {
namespace fs = std::filesystem;
constexpr auto gltf_importer = "gltf";
constexpr auto obj_importer = "obj";
constexpr auto fbx_importer = "fbx";
constexpr auto pbrt_importer = "pbrt";
constexpr auto blend_importer = "blend";
constexpr auto image_importer = "image";
// Existing imports use this opaque subobject key to resolve the Scene's asset ID.
constexpr auto scene_source_key = "prefab";

std::string path_text(fs::path const& path) {
    auto const text = path.generic_u8string();
    return {reinterpret_cast<char const*>(text.data()), text.size()};
}

std::string hash_text(std::string_view const text) {
    return hash_asset_bytes({reinterpret_cast<std::uint8_t const*>(text.data()), text.size()});
}

std::string graph_fingerprint(scene::EntityWorld const& graph) { return hash_text(scene::encode_native_graph(graph)); }

std::string scene_fingerprint(scene::SceneDocument const& document) {
    return hash_text(scene::encode_native_graph(document) + scene::native_graph_json::encode_scene_settings(document).dump());
}

scene::EntityWorld remap_graph_ids(scene::EntityWorld graph, scene::EntityId first, scene::EntityId* active_environment = nullptr) {
    std::unordered_map<scene::EntityId, scene::EntityId> ids;
    graph.next_entity_id = first;
    auto records = graph.records();
    for (auto& entity : records) {
        auto const id = scene::allocate_entity_id(graph);
        ids.emplace(entity.id, id);
        entity.id = id;
    }
    for (auto& entity : records) {
        if (entity.parent != 0) {
            entity.parent = ids.at(entity.parent);
        }
    }
    auto const next = graph.next_entity_id;
    if (active_environment && *active_environment) {
        *active_environment = ids.at(*active_environment);
    }
    graph.replace_all(std::move(records));
    graph.next_entity_id = next;
    return graph;
}

// This comparison is for display only. Names never authorize entity ID reuse.
std::string hierarchy_changes(scene::EntityWorld const& current, scene::EntityWorld const& incoming) {
    auto summarize = [](scene::EntityWorld const& graph) {
        auto                                               records = graph.records();
        std::map<scene::EntityId, std::string>             names;
        std::map<std::string, std::vector<nlohmann::json>> members;
        for (auto const& entity : records) {
            names.emplace(entity.id, entity.name);
        }
        for (auto const& entity : records) {
            auto fields = scene::native_graph_json::encode_entity(entity);
            fields.erase("id");
            fields.erase("parent");
            if (entity.parent) {
                fields["parent_name"] = names.at(entity.parent);
            }
            members[entity.name].push_back(std::move(fields));
        }
        return members;
    };
    auto        before = summarize(current);
    auto        after = summarize(incoming);
    std::string summary;
    for (auto const& [name, values] : before) {
        if (!after.contains(name)) {
            summary += "\nRemoved · " + name;
        } else if (values.size() != 1 || after.at(name).size() != 1) {
            summary += std::format("\nAmbiguous · {} ({} to {} members)", name, values.size(), after.at(name).size());
        } else if (values != after.at(name)) {
            summary += "\nChanged · " + name;
            auto const& old = values.front();
            auto const& next = after.at(name).front();
            std::string changes;
            auto        changed = [&](std::string key) {
                if (key == "basis")
                    key = "rotation or scale";
                if (key == "parent_name")
                    key = "parent";
                std::ranges::replace(key, '_', ' ');
                if (!changes.empty())
                    changes += ", ";
                changes += key;
            };
            for (auto const& [key, value] : old.items())
                if (!next.contains(key) || next.at(key) != value)
                    changed(key);
            for (auto const& [key, value] : next.items())
                if (!old.contains(key))
                    changed(key);
            if (!changes.empty())
                summary += " (" + changes + ")";
        }
    }
    for (auto const& [name, values] : after) {
        if (!before.contains(name)) {
            summary += "\nAdded · " + name;
        }
    }
    return summary;
}

bool same_imported_hierarchy(scene::EntityWorld const& current, scene::EntityWorld const& incoming) {
    return graph_fingerprint(remap_graph_ids(current, 1)) == graph_fingerprint(remap_graph_ids(incoming, 1));
}

using project::native_files::same_path;

bool imports_from(AssetRecord const& record, fs::path const& source) {
    return same_path(record.source, source) || (record.import_provenance && same_path(record.import_provenance->original_source, source));
}

AssetRecord const* import_owner(AssetDatabase const& database, AssetId existing, fs::path const& source) {
    if (existing) {
        return database.find(existing);
    }
    auto const records = database.records();
    auto const found = std::ranges::find_if(records, [&](AssetRecord const& record) { return imports_from(record, source); });
    return found == records.end() ? nullptr : &*found;
}

struct ImportRun {
    fs::path                                                      source;
    std::optional<ImportProvenance>                               provenance{};
    std::optional<fs::path>                                       destination_folder{};
    bool                                                          refresh = false;
    SharedCollision                                               mesh_import_collision = SharedCollision::Bounds;
    std::unordered_set<std::string>                               ambiguous{};
    std::set<fs::path, project::native_files::PathLess>           occupied_names{};
    std::map<fs::path, unsigned, project::native_files::PathLess> next_name_suffix{};
    bool                                                          occupied_names_initialized = false;

    ImportCorrespondence* plan = nullptr;

    bool preserve_existing(std::optional<ImportProvenance> const& previous, std::string_view key) {
        if (plan || !provenance.has_value() || provenance->allow_index_matches || key.find(":index:") == std::string_view::npos ||
            (previous && previous->fingerprint == provenance->fingerprint)) {
            return false;
        }
        static_cast<void>(ambiguous.emplace(key));
        return true;
    }
};

std::string utf8_stem(std::filesystem::path const& path) {
    auto const text = path.stem().u8string();
    return {reinterpret_cast<char const*>(text.data()), text.size()};
}

std::string clean_import_name(std::string name) {
    for (auto& character : name) {
        if (static_cast<unsigned char>(character) < 32U || std::string_view(R"(<>:"/\|?*)").contains(character)) {
            character = '_';
        }
    }
    return name.find_first_not_of(" .") == std::string::npos ? "Imported" : name;
}

fs::path import_folder(AssetDatabase const& database, ImportRun const& run) {
    std::set<fs::path, project::native_files::PathLess> occupied;
    std::optional<fs::path>                             existing;
    auto const                                          parent = run.destination_folder.value_or(fs::path{});
    for (auto const& entry : database.records()) {
        bool const member = run.provenance && entry.import_provenance ? run.provenance->group == entry.import_provenance->group
                                                                      : same_path(entry.source, run.source);
        if (member) {
            if (entry.source_key == scene_source_key) {
                return entry.folder;
            }
            existing = entry.folder.parent_path();
        }
        auto folder = entry.folder;
        while (!folder.empty() && !same_path(folder.parent_path(), parent)) {
            folder = folder.parent_path();
        }
        if (!folder.empty()) {
            occupied.insert(folder);
        }
    }
    if (existing) {
        return *existing;
    }
    auto const stem = native_asset_filename(clean_import_name(utf8_stem(run.source)), AssetKind::Scene).stem();
    auto       folder = parent / stem;
    for (unsigned suffix = 2; occupied.contains(folder); ++suffix) {
        folder = parent / (stem.native() + L" " + std::to_wstring(suffix));
    }
    return folder;
}

AssetId store(AssetDatabase& database, ImportRun& run, std::string key, std::string name, std::filesystem::path const& default_folder,
              AssetPayload payload, bool const refresh, std::string imported_graph = {}) {
    auto provenance = run.provenance;
    if (provenance) {
        provenance->imported_graph = std::move(imported_graph);
    }
    if (auto const* record = database.find(run.source, key)) {
        auto const id = record->id;
        if (refresh) {
            database.replace(id, std::move(payload));
        }
        if (provenance) {
            database.set_import_source(id, run.source, std::move(*provenance));
        }
        return id;
    }

    if (!run.occupied_names_initialized) {
        run.destination_folder = import_folder(database, run);
        for (auto const& entry : database.records()) {
            run.occupied_names.insert(entry.folder / native_asset_filename(entry.name, entry.kind()).stem());
        }
        run.occupied_names_initialized = true;
    }
    auto const folder = default_folder.empty() ? *run.destination_folder : *run.destination_folder / default_folder;
    name = clean_import_name(std::move(name));
    std::string candidate = name;
    auto const  kind = std::holds_alternative<SceneAsset>(payload) ? AssetKind::Scene : AssetKind::StaticMesh;
    // The catalog shares display names across all asset kinds in the same folder.
    auto const name_path = [&](std::string_view value) { return folder / native_asset_filename(value, kind).stem(); };
    auto&      next_suffix = run.next_name_suffix[name_path(name)];
    next_suffix = std::max(next_suffix, 2U);
    while (run.occupied_names.contains(name_path(candidate))) {
        candidate = name + " " + std::to_string(next_suffix++);
    }
    auto const path = name_path(candidate);
    auto const result =
        database.create(std::move(candidate), std::move(payload), folder, run.source, std::move(key), std::move(provenance));
    run.occupied_names.insert(path);
    return result;
}

void review_compression(NativeImportProposal& proposal, Texture2DAsset& texture, std::string key, std::string title, std::string parent) {
    ImportReviewRow row{std::move(key), std::move(title), {}};
    row.parent = std::move(parent);
    for (auto& choice : texture_compression_choices(texture))
        row.choices.push_back({std::move(choice.value), std::move(choice.label)});
    auto const decision = proposal.decisions.find(row.key);
    row.selected = decision == proposal.decisions.end() ? std::string(texture_compression_value(texture)) : decision->second;
    std::string fallback;
    if (texture.normal_selection && row.selected == "normal_error" && !row.allows(row.selected)) {
        row.warning = true;
        fallback = std::format("\nSwitched to Auto. {}", normal_selection_exclusion(texture));
        row.selected = "automatic";
        if (decision != proposal.decisions.end())
            decision->second = row.selected;
    }
    if (row.allows(row.selected)) {
        set_texture_compression(texture, row.selected);
        row.detail =
            std::format("{} × {} px · {}", texture.extent.width, texture.extent.height, texture_compression_label(texture.compression));
        if (texture.compression == TextureCompression::BC5)
            row.detail += "\nXY only. Reconstructs positive Z.";
        if (texture.normal_selection) {
            row.detail += std::format("\nAuto · normal error, {:g}° sampled limit.", texture.normal_selection->limit_degrees);
        }
        row.detail += fallback;
    } else {
        row.blocking = true;
        row.detail = "The selected compression no longer fits this texture. Choose another format.";
        row.selected.clear();
        set_texture_compression(texture, "automatic");
    }
    proposal.review.rows.push_back(std::move(row));
}

AssetId import_image(AssetDatabase& database, ImportRun& run, std::string key, std::string name, Texture2DAsset texture, bool const refresh,
                     TextureGroup group = TextureGroup::Unused, std::vector<AssetRecord>* image_edits = nullptr,
                     std::vector<std::string>* diagnostics = nullptr) {
    auto const* record = database.find(run.source, key);
    if (record) {
        if (!refresh || run.preserve_existing(record->import_provenance, key)) {
            return record->id;
        }
        if (auto const* previous = record->get<Texture2DAsset>()) {
            texture.color_space = previous->color_space;
            texture.max_dimension = previous->max_dimension;
            texture.normal_selection = previous->normal_selection;
            if (previous->compression_override) {
                texture.compression_override = true;
                texture.compression = previous->compression;
            }
            texture.generate_mips = previous->generate_mips;
        }
    }
    if (texture.extent.width == 0U) {
        auto const [width, height] = platform::texture_image_dimensions(texture.image->bytes());
        texture.extent = {.width = width, .height = height};
    }
    texture.group = group;
    if (run.plan) {
        auto const parent = run.plan->mapping_key(key);
        review_compression(run.plan->proposal, texture, "compression:" + parent, "Compression · " + name, parent);
    } else {
        bool const measured = texture.normal_selection.has_value();
        apply_texture_import_policy(texture, group);
        if (measured && !texture.normal_selection && diagnostics) {
            diagnostics->push_back(std::format("{} switched to Auto. {}", name, normal_selection_exclusion(texture)));
        }
    }
    if (record && image_edits) {
        auto edit = *record;
        if (edit.revision == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("Asset revision exhausted.");
        ++edit.revision;
        edit.payload = std::make_shared<AssetPayload>(std::move(texture));
        edit.deferred_payload.reset();
        image_edits->push_back(std::move(edit));
        return record->id;
    }
    return store(database, run, std::move(key), std::move(name), L"Textures", std::move(texture), refresh);
}

} // namespace

namespace {
std::vector<AssetId> import_model_meshes(AssetDatabase& staged, ModelSource const& model, ImportRun& run,
                                         std::vector<std::string>* diagnostics = nullptr) {
    std::unordered_map<ImageAsset const*, AssetId>      images;
    std::unordered_map<ImageAsset const*, TextureGroup> groups;
    for (auto const& identity : model.material_sources) {
        if (!identity.surface)
            continue;
        for (std::size_t slot = 0; slot < material_texture_count; ++slot) {
            auto const property = static_cast<MaterialProperty>(static_cast<unsigned>(MaterialProperty::BaseColorTexture) + slot);
            if (property == MaterialProperty::MetallicRoughnessTexture && identity.metallic_roughness) {
                auto const& expression = *identity.metallic_roughness;
                groups[expression.primary.image.get()] = TextureGroup::Preserve;
                if (expression.metallic)
                    groups[expression.metallic.get()] = TextureGroup::Preserve;
                continue;
            }
            if (auto const& binding = material_texture(*identity.surface, property); binding.image)
                include_texture_usage(groups[binding.image.get()], *identity.surface, slot);
        }
    }
    bool const incomplete_bake =
        run.plan && model.format == ModelFormat::Blend &&
        std::ranges::any_of(model.material_sources, [](auto const& member) { return std::ranges::contains(member.missing_bindings, "*"); });
    if (incomplete_bake && diagnostics)
        diagnostics->push_back("Incomplete Blender evaluation. Retained existing image products until source repair.");
    std::vector<AssetRecord> image_edits;
    for (auto const& image : model.images) {
        auto const key = "texture:" + image.key;
        auto const reference = run.plan ? run.plan->borrowed(key) : AssetId{};
        auto const id =
            reference ? reference
                      : import_image(staged, run, key, image.name, Texture2DAsset{.image = image.image, .color_space = image.color_space},
                                     run.refresh && !incomplete_bake, groups[image.image.get()], &image_edits, diagnostics);
        static_cast<void>(images.emplace(image.image.get(), id));
    }
    if (!image_edits.empty()) {
        // A split material can refresh both dimensions in one model reimport.
        // Check the authored recipe against the complete new image set.
        staged = staged.with_changes(image_edits);
        if (run.provenance) {
            for (auto const& edit : image_edits)
                staged.set_import_source(edit.id, run.source, *run.provenance);
        }
    }
    if (run.plan) {
        for (auto const& image : model.images) {
            run.plan->describe("texture:" + image.key, *staged.find(images.at(image.image.get())));
        }
    }
    auto const imported_material = [&](ModelMaterialSource const& identity) {
        if (identity.surface == nullptr) {
            throw std::invalid_argument("The imported primitive is missing its material data.");
        }
        MaterialAsset material{.surface = *identity.surface, .textures = {}};
        for (std::size_t slot = 0U; slot < material.textures.size(); ++slot) {
            auto const  property = static_cast<MaterialProperty>(static_cast<unsigned>(MaterialProperty::BaseColorTexture) + slot);
            auto const* expression = property == MaterialProperty::MetallicRoughnessTexture && identity.metallic_roughness
                                         ? &*identity.metallic_roughness
                                         : nullptr;
            auto const& binding = expression ? expression->primary : material_texture(material.surface, property);
            if (binding.image) {
                material.textures[slot] = {.texture = images.at(binding.image.get()),
                                           .texcoord = binding.texcoord,
                                           .address_u = binding.address_u,
                                           .address_v = binding.address_v,
                                           .transform = binding.transform,
                                           .sampling = binding.sampling};
                if (expression) {
                    material.textures[slot].metallic_roughness = MetallicRoughnessExpression{
                        .channels = expression->channels,
                        .metallic_texture = expression->metallic ? images.at(expression->metallic.get()) : AssetId{},
                        .metallic_mapping = expression->metallic_mapping};
                    material.surface.metallic_texture = {};
                }
                material_detail::set_texture_binding(material.surface, property, {});
            }
        }
        return material;
    };
    std::map<std::string, AssetId> materials;
    if (run.plan) {
        for (auto const& identity : model.material_sources) {
            auto const key = "material:" + identity.key;
            if (!identity.surface || materials.contains(key)) {
                continue;
            }
            auto id = run.plan->borrowed(key);
            if (!id) {
                auto const* old = staged.find(run.source, key);
                auto const  saved = run.provenance;
                auto        material = imported_material(identity);
                material = merge_import_material(old, std::move(material), *run.provenance, run.plan->proposal.review,
                                                 run.plan->proposal.decisions, identity.missing_bindings, key);
                auto const& s = material.surface;
                bool const  changed = !old || s.medium_inside_density || s.medium_outside_density || s.medium_inside_spectrum ||
                                      s.medium_outside_spectrum ||
                                      (old->import_provenance && old->import_provenance->fingerprint != run.provenance->fingerprint) ||
                                      material_import_parameters(*old->get<MaterialAsset>()) != material_import_parameters(material);
                id = store(staged, run, key, identity.name, L"Materials", std::move(material), changed);
                run.provenance = saved;
            }
            materials.emplace(key, id);
            run.plan->describe(key, *staged.find(id));
        }
    }
    auto const default_material = [&](std::size_t const index) {
        auto const& identity = model.material_sources.at(index);
        auto const  key = "material:" + identity.key;
        if (run.plan) {
            return materials.at(key);
        }
        if (auto const* record = staged.find(run.source, key)) {
            if (!run.refresh || run.preserve_existing(record->import_provenance, key)) {
                return record->id;
            }
            auto const id = record->id;
            if (run.provenance) {
                staged.set_import_source(id, run.source, *run.provenance);
            }
            return id;
        }
        return store(staged, run, key, identity.name, L"Materials", imported_material(identity), false);
    };

    std::vector<AssetId> imported(model.mesh_sources.size());
    for (std::size_t i = 0U; i < imported.size(); ++i) {
        auto const& entry = model.mesh_sources[i];
        if (entry.primitives.empty()) {
            continue;
        }
        auto const  source_key = "mesh:" + entry.key;
        auto const* previous = staged.find(run.source, source_key);
        if (previous != nullptr && (!run.refresh || run.preserve_existing(previous->import_provenance, source_key))) {
            imported[i] = previous->id;
            continue;
        }
        // Retain the old payload while dependent material insertion can grow the registry.
        auto const  old_payload = previous != nullptr ? previous->payload_data() : nullptr;
        auto const* old_mesh = old_payload ? std::get_if<StaticMeshAsset>(old_payload.get()) : nullptr;
        auto const  previous_import = previous != nullptr ? previous->import_provenance : std::nullopt;
        // Reimport replaces source geometry while retaining native slot edits and collision policy.
        auto mesh = old_mesh != nullptr ? *old_mesh : StaticMeshAsset{};
        if (!old_mesh) {
            mesh.collision = run.mesh_import_collision;
        }
        ImportSlots correspondence(run.plan, previous, entry, model);
        mesh.primitives.clear();
        mesh.canonical = entry.canonical;
        mesh.variants.clear();
        mesh.primitives.reserve(entry.primitives.size());
        std::unordered_map<std::string, unsigned> slots;
        std::unordered_map<std::size_t, unsigned> primitive_slots;
        std::unordered_set<std::size_t>           variant_primitives;
        for (auto const& variant : entry.variants) {
            for (auto const& binding : variant.bindings) {
                variant_primitives.insert(binding.primitive);
            }
        }
        std::unordered_set<unsigned> occupied_slots;
        for (auto const index : entry.primitives) {
            auto const& identity = model.material_sources.at(index);
            // Defaults may be shared while variants differ per primitive. Those
            // primitives need independent durable slots for ordinary overrides.
            auto const slot_key = variant_primitives.contains(index)
                                      ? identity.key + "/primitive:" + std::to_string(model.meshes.at(index)->source_primitive_index)
                                      : identity.key;
            auto const [slot, inserted] = slots.try_emplace(slot_key, static_cast<unsigned>(mesh.slots.size()));
            if (inserted && run.plan) {
                slot->second = correspondence.resolve(mesh, index, slot_key, clean_import_name(identity.name), default_material(index));
            } else if (inserted) {
                if (old_mesh != nullptr && std::ranges::contains(old_mesh->slots, slot_key, &MaterialSlot::source_key)) {
                    static_cast<void>(run.preserve_existing(previous_import, "material:" + identity.key));
                }
                auto name = clean_import_name(identity.name);
                auto old = std::ranges::find(mesh.slots, slot_key, &MaterialSlot::source_key);
                if (old == mesh.slots.end()) {
                    old = std::ranges::find_if(mesh.slots, [&](auto const& candidate) {
                        auto const row = static_cast<unsigned>(&candidate - mesh.slots.data());
                        return !occupied_slots.contains(row) &&
                               (candidate.source_key == identity.key || (candidate.source_key.empty() && candidate.name == name));
                    });
                }
                if (old != mesh.slots.end()) {
                    slot->second = static_cast<unsigned>(old - mesh.slots.begin());
                    if (old->id.empty()) {
                        old->id = old->name;
                    }
                    old->source_key = slot_key;
                } else {
                    auto const base_name = name;
                    for (unsigned suffix = 2U; std::ranges::find(mesh.slots, name, &MaterialSlot::name) != mesh.slots.end(); ++suffix) {
                        name = base_name + " " + std::to_string(suffix);
                    }
                    mesh.slots.push_back({.name = std::move(name),
                                          .material = default_material(index),
                                          .id = asset_id_string(new_asset_id()),
                                          .source_key = slot_key});
                }
                occupied_slots.insert(slot->second);
            }
            primitive_slots.emplace(index, slot->second);
            auto const& geometry = model.meshes.at(index);
            mesh.primitives.push_back({.mesh = mesh.weld_vertices ? weld_mesh_vertices(*geometry) : geometry, .slot = slot->second});
        }
        for (auto const& source : entry.variants) {
            MaterialVariant variant{.name = source.name, .key = source.key, .materials = {}};
            for (auto const& binding : source.bindings) {
                auto const slot = primitive_slots.find(binding.primitive);
                if (slot == primitive_slots.end()) {
                    throw std::invalid_argument("A material variant references an unknown primitive.");
                }
                variant.materials.push_back(
                    {.slot = mesh.slots.at(slot->second).identifier(), .material = default_material(binding.material)});
            }
            mesh.variants.push_back(std::move(variant));
        }
        if (run.plan) {
            run.plan->validate_mesh(mesh, entry.name, staged);
            run.provenance->import_state = correspondence.state();
        }
        imported[i] = store(staged, run, source_key, entry.name, L"Meshes", std::move(mesh), run.refresh);
        if (run.plan) {
            run.provenance->import_state.clear();
            run.plan->describe(source_key, *staged.find(imported[i]));
        }
    }
    return imported;
}

std::vector<AssetId> import_model_environments(AssetDatabase& staged, ModelSource const& model, ImportRun& run) {
    std::vector<AssetId> imported;
    imported.reserve(model.environments.size());
    for (auto const& environment : model.environments) {
        if (!environment.image)
            throw std::invalid_argument("An imported environment needs an HDR image payload.");
        static_cast<void>(platform::decode_hdr_image(environment.image->bytes()));
        imported.push_back(store(staged, run, "environment:" + environment.key, environment.name, L"Environments",
                                 EnvironmentTextureAsset{.encoded = {environment.image->bytes().begin(), environment.image->bytes().end()},
                                                         .image_based = environment.image_based},
                                 run.refresh));
    }
    return imported;
}

AssetId import_model_animation(AssetDatabase& staged, ModelSource const& model, ImportRun& run) {
    if (!model.animation) {
        return {};
    }
    auto animation = *model.animation;
    for (auto const& material : model.material_sources) {
        if (material.source_index) {
            if (auto const borrowed = run.plan ? run.plan->borrowed("material:" + material.key) : AssetId{}) {
                animation.materials.at(*material.source_index) = borrowed;
            } else if (auto const* native = staged.find(run.source, "material:" + material.key)) {
                animation.materials.at(*material.source_index) = native->id;
            }
        }
    }
    return store(staged, run, "animation:set", utf8_stem(run.source) + " Animations", L"Animations", std::move(animation), run.refresh);
}

SceneAsset build_model_scene(fs::path const& input, ModelSource const& model, std::vector<AssetId> const& meshes,
                             std::vector<AssetId> const& environments, AssetId const animation) {
    scene::EntityWorld  definition;
    scene::EntityRecord root;
    root.name = clean_import_name(utf8_stem(input));
    root.id = scene::allocate_entity_id(definition);
    if (animation) {
        root.components.animation_player =
            scene::AnimationPlayerComponent{.source = animation, .playing = model.animation && !model.animation->clips.empty()};
    }
    auto const root_id = root.id;
    definition.insert(std::move(root));
    definition.reserve(model.nodes.size() + 1U);
    std::vector<scene::EntityId> ids;
    ids.reserve(model.nodes.size());
    for (auto const& node : model.nodes) {
        auto const parent = node.parent ? ids.at(*node.parent) : root_id;
        if (node.mesh) {
            ids.push_back(scene::place_mesh(definition, meshes.at(*node.mesh), clean_import_name(node.name)));
        } else {
            scene::EntityRecord group;
            group.id = scene::allocate_entity_id(definition);
            group.name = clean_import_name(node.name);
            group.parent = parent;
            ids.push_back(group.id);
            definition.insert(std::move(group));
        }
        auto entity = definition.record(ids.back());
        entity.parent = parent;
        entity.local_basis = node.transform;
        entity.position = {node.transform._41, node.transform._42, node.transform._43};
        entity.local_basis._41 = 0.0F;
        entity.local_basis._42 = 0.0F;
        entity.local_basis._43 = 0.0F;
        if (node.camera) {
            auto const& camera = model.cameras.at(*node.camera);
            entity.components.camera = scene::CameraComponent{
                .near_distance_m = camera.near_distance_m,
                .far_distance_m = camera.far_distance_m.value_or(0.F),
                .vertical_fov_degrees = DirectX::XMConvertToDegrees(camera.vertical_fov_radians),
                .projection_kind = camera.projection == ModelCameraSource::Projection::Orthographic ? scene::CameraProjection::Orthographic
                                                                                                    : scene::CameraProjection::Perspective,
                .aspect_ratio = camera.aspect_ratio.value_or(0.F),
                .orthographic_width_m = camera.orthographic_magnification.x * 2,
                .orthographic_height_m = camera.orthographic_magnification.y * 2,
                .medium_absorption = camera.medium_absorption,
                .medium_scattering = camera.medium_scattering,
                .medium_anisotropy = camera.medium_anisotropy};
        }
        if (node.light) {
            auto const& light = model.lights.at(*node.light);
            auto const  kind = light.kind == ModelLightSource::Kind::Directional ? scene::LightKind::Directional
                               : light.kind == ModelLightSource::Kind::Area      ? scene::LightKind::Area
                               : light.kind == ModelLightSource::Kind::Spot      ? scene::LightKind::Spot
                                                                                 : scene::LightKind::Point;
            entity.components.light = scene::LightComponent{kind,
                                                            {.color = light.color,
                                                             .intensity = light.intensity * scene::rec709_luminance(light.color),
                                                             .range = light.range_m.value_or(0.F),
                                                             .inner_degrees = DirectX::XMConvertToDegrees(light.inner_cone_radians),
                                                             .outer_degrees = DirectX::XMConvertToDegrees(light.outer_cone_radians),
                                                             .shadows = light.shadows,
                                                             .width_m = light.width_m,
                                                             .height_m = light.height_m,
                                                             .ellipse = light.ellipse}};
        }
        entity.components.visibility = scene::VisibilityComponent{node.visible};
        if (node.animation_node) {
            entity.components.animation_node =
                scene::AnimationNodeComponent{.index = *node.animation_node, .apply_transform = node.animation_transform};
        }
        definition.replace(std::move(entity));
        if (node.environment) {
            auto const&         environment = model.environments.at(*node.environment);
            scene::EntityRecord component;
            component.id = scene::allocate_entity_id(definition);
            component.name = environment.name;
            component.parent = ids.back();
            component.local_basis = environment.transform;
            component.position = {environment.transform._41, environment.transform._42, environment.transform._43};
            component.local_basis._41 = component.local_basis._42 = component.local_basis._43 = 0.F;
            component.components.environment =
                scene::Environment{.strength = environment.strength, .texture = environments.at(*node.environment)};
            definition.insert(std::move(component));
        }
    }
    auto graph = scene::SceneDocument{scene::capture_subgraph(definition, root_id)};
    scene::select_graph_environment(graph);
    return {.graph = std::move(graph)};
}
} // namespace

std::vector<AssetId> import_model_assets(AssetDatabase& database, fs::path const& input, ModelSource const& model, bool const reimport,
                                         SharedCollision collision) {
    auto      staged = database;
    ImportRun run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport, .mesh_import_collision = collision};
    auto      imported = import_model_meshes(staged, model, run);
    static_cast<void>(import_model_environments(staged, model, run));
    static_cast<void>(import_model_animation(staged, model, run));
    staged.validate();
    database = std::move(staged);
    return imported;
}

AssetId import_model_scene(AssetDatabase& database, fs::path const& input, ModelSource const& model, bool const reimport,
                           SharedCollision collision) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset.Import.Publish", tajs::diagnostics::Category::Asset);
    auto       staged = database;
    ImportRun  run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport, .mesh_import_collision = collision};
    auto const meshes = import_model_meshes(staged, model, run);
    auto const environments = import_model_environments(staged, model, run);
    auto const animation = import_model_animation(staged, model, run);
    auto       incoming = build_model_scene(input, model, meshes, environments, animation);
    if (auto const* previous = staged.find(run.source, scene_source_key); reimport && previous) {
        auto const* current = previous->get<SceneAsset>();
        if (!current || !same_imported_hierarchy(current->graph, incoming.graph)) {
            throw std::invalid_argument("Reimport changed the Scene hierarchy. Use native import and explicitly Preserve or Replace it.");
        }
        incoming = *current;
    }
    auto const result = store(staged, run, scene_source_key, utf8_stem(input), {}, std::move(incoming), reimport);
    staged.validate();
    database = std::move(staged);
    return result;
}

std::vector<AssetId> import_gltf_assets(AssetDatabase& database, fs::path const& input, ModelSource const& model, bool const reimport,
                                        SharedCollision collision) {
    return import_model_assets(database, input, model, reimport, collision);
}

AssetId import_gltf_scene(AssetDatabase& database, fs::path const& input, ModelSource const& model, bool const reimport,
                          SharedCollision collision) {
    return import_model_scene(database, input, model, reimport, collision);
}

namespace {
AssetPayload decode_texture_source(std::span<std::uint8_t const> bytes, AssetKind const kind) {
    if (kind == AssetKind::EnvironmentTexture) {
        static_cast<void>(platform::decode_hdr_image(bytes));
        return EnvironmentTextureAsset{{bytes.begin(), bytes.end()}};
    }
    if (kind != AssetKind::Texture2D) {
        throw std::invalid_argument("Expected a texture asset kind.");
    }
    static_cast<void>(platform::decode_texture_image(bytes, 1U));
    auto const [width, height] = platform::texture_image_dimensions(bytes);
    return Texture2DAsset{.image = std::make_shared<ImageAsset const>(ImageAsset::imported(bytes)),
                          .extent = {.width = width, .height = height}};
}

AssetId import_image_source(AssetDatabase& database, AssetPayload payload, ImportRun& run) {
    auto name = utf8_stem(run.source);
    if (auto* texture = std::get_if<Texture2DAsset>(&payload)) {
        return import_image(database, run, "texture", std::move(name), std::move(*texture), run.refresh);
    }
    if (!std::holds_alternative<EnvironmentTextureAsset>(payload)) {
        throw std::invalid_argument("Expected a texture payload.");
    }
    return store(database, run, "environment", std::move(name), L"Environments", std::move(payload), run.refresh);
}

// Keep the bytes reviewed by this transaction alive across queued saves and Undo.
// ScratchVector spills large inputs to delete-on-close backing.
void capture_snapshot(NativeImportSource& source) {
    if (!source.snapshot.files.empty() || source.files.empty())
        return;
    using Blobs = std::unordered_map<std::string, platform::ScratchVector<std::uint8_t>>;
    auto           blobs = std::make_shared<Blobs>();
    ImportSnapshot snapshot;
    snapshot.primary = source.path.filename();
    for (auto const& file : source.files) {
        auto const original = file.source.empty() ? source.path.parent_path() / file.path : file.source;
        auto const generated = std::ranges::find(source.generated_files, file.path, &ImportGeneratedFile::path);
        auto const input = generated == source.generated_files.end() ? platform::MappedFile(original) : platform::MappedFile{};
        auto const bytes = generated == source.generated_files.end() ? input.bytes() : std::span<std::uint8_t const>(generated->bytes);
        if (file.path.has_root_path() || !file.path.has_filename() || file.path == L".." || file.path == L"." ||
            file.path != file.path.lexically_normal() || file.path.native().find(L':') != std::wstring::npos || bytes.size() > UINT32_MAX)
            throw std::runtime_error("Cannot retain source file in project storage: " + path_text(file.path));
        auto const [entry, added] = blobs->try_emplace(file.fingerprint, bytes.begin(), bytes.end());
        if (hash_asset_bytes(added ? std::span<std::uint8_t const>(entry->second) : bytes) != file.fingerprint)
            throw std::runtime_error("Source changed while importing: " + path_text(original));
        snapshot.files.push_back({file.path, file.fingerprint, bytes.size()});
    }
    snapshot.visit = [blobs](SnapshotFile const& file, ImportSnapshot::Consumer const& consume) { consume(blobs->at(file.fingerprint)); };
    source.snapshot = std::move(snapshot);
}

struct ReplayDirectory {
    fs::path root = fs::temp_directory_path() / ("tajs-replay-" + asset_id_string(new_asset_id()));
    ReplayDirectory() {
        if (!fs::create_directory(root))
            throw std::runtime_error("Cannot create source replay directory.");
    }
    ReplayDirectory(ReplayDirectory const&) = delete;
    ReplayDirectory& operator=(ReplayDirectory const&) = delete;
    ~ReplayDirectory() {
        std::error_code error;
        fs::remove_all(root, error);
    }
};

AssetRecord const* snapshot_owner(AssetDatabase const& database, AssetRecord const* selected) {
    if (!selected || !selected->import_provenance)
        return nullptr;
    if (!selected->import_provenance->snapshot.files.empty())
        return selected;
    if (auto const* scene = database.find(selected->source, scene_source_key);
        scene && scene->import_provenance && scene->import_provenance->group == selected->import_provenance->group &&
        !scene->import_provenance->snapshot.files.empty())
        return scene;
    return nullptr;
}

fs::path materialize_snapshot(ImportSnapshot const& snapshot, fs::path const& root, fs::path const& filename) {
    std::size_t depth = 0;
    for (auto const& file : snapshot.files) {
        std::size_t parents = 0;
        for (auto const& part : file.path) {
            if (part != L"..")
                break;
            ++parents;
        }
        depth = std::max(depth, parents);
    }
    auto parent = root;
    for (std::size_t i = 0; i < depth; ++i)
        parent /= L"Source";
    for (auto const& file : snapshot.files) {
        auto const target = (parent / file.path).lexically_normal();
        auto const relative = target.lexically_relative(root);
        if (file.path.has_root_path() || !file.path.has_filename() || file.path == L".." || file.path == L"." ||
            file.path != file.path.lexically_normal() || file.path.native().find(L':') != std::wstring::npos || relative.empty() ||
            *relative.begin() == L".." || fs::exists(target))
            throw std::runtime_error("Invalid snapshot path: " + path_text(file.path));
        fs::create_directories(target.parent_path());
        snapshot.visit(file, [&](auto bytes) {
            if (bytes.size() != file.size || hash_asset_bytes(bytes) != file.fingerprint)
                throw std::runtime_error("Damaged source snapshot: " + path_text(file.path));
            platform::write_atomic_file(target, [&](std::ostream& output) { platform::write_blocks(output, bytes); });
        });
    }
    return parent / filename;
}

std::unordered_set<std::string> source_objects(ModelSource const& model) {
    std::unordered_set<std::string> objects{scene_source_key};
    if (model.animation) {
        objects.insert("animation:set");
    }
    for (auto const& mesh : model.mesh_sources) {
        if (mesh.primitives.empty()) {
            continue;
        }
        static_cast<void>(objects.insert("mesh:" + mesh.key));
        for (auto const primitive : mesh.primitives) {
            static_cast<void>(objects.insert("material:" + model.material_sources.at(primitive).key));
        }
        for (auto const& variant : mesh.variants) {
            for (auto const& binding : variant.bindings) {
                objects.insert("material:" + model.material_sources.at(binding.material).key);
            }
        }
    }
    for (auto const& image : model.images) {
        static_cast<void>(objects.insert("texture:" + image.key));
    }
    for (auto const& environment : model.environments) {
        static_cast<void>(objects.insert("environment:" + environment.key));
    }
    return objects;
}
} // namespace

AssetPayload read_texture_source(fs::path const& source, AssetKind const kind) {
    return decode_texture_source(platform::MappedFile(source).bytes(), kind);
}

AssetId import_texture_asset(AssetDatabase& database, fs::path const& input, AssetPayload payload, bool const reimport) {
    ImportRun run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport};
    return import_image_source(database, std::move(payload), run);
}

bool is_model_source(fs::path const& path) {
    auto const extension = path.extension().wstring();
    return _wcsicmp(extension.c_str(), L".gltf") == 0 || _wcsicmp(extension.c_str(), L".glb") == 0 ||
           _wcsicmp(extension.c_str(), L".obj") == 0 || _wcsicmp(extension.c_str(), L".fbx") == 0 ||
           _wcsicmp(extension.c_str(), L".pbrt") == 0 || _wcsicmp(extension.c_str(), L".blend") == 0;
}

std::optional<AssetKind> native_import_source_kind(fs::path const& path) {
    if (is_model_source(path)) {
        return AssetKind::Scene;
    }
    auto const extension = path.extension().wstring();
    auto const matches = [&](wchar_t const* value) { return _wcsicmp(extension.c_str(), value) == 0; };
    if (matches(L".hdr") || matches(L".pfm") || matches(L".exr")) {
        return AssetKind::EnvironmentTexture;
    }
    if (matches(L".png") || matches(L".jpg") || matches(L".jpeg") || matches(L".tif") || matches(L".tiff") || matches(L".bmp") ||
        matches(L".tga") || matches(L".dds") || matches(L".webp") || matches(L".ktx2")) {
        return AssetKind::Texture2D;
    }
    return std::nullopt;
}

ModelSource load_model_source(fs::path const& path, ModelSourceFile const& observe, bool const include_unused_images,
                              ModelImportOptions options) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset.Import.Source", tajs::diagnostics::Category::Asset);
    auto const extension = path.extension().wstring();
    if (_wcsicmp(extension.c_str(), L".obj") == 0) {
        return load_obj(path, observe, include_unused_images, options);
    }
    if (_wcsicmp(extension.c_str(), L".fbx") == 0) {
        return load_fbx(path, observe, include_unused_images, options);
    }
    if (_wcsicmp(extension.c_str(), L".pbrt") == 0) {
        return load_pbrt(path, observe, include_unused_images, options);
    }
    if (_wcsicmp(extension.c_str(), L".blend") == 0) {
        return load_blend(path, observe, include_unused_images, options);
    }
    if (_wcsicmp(extension.c_str(), L".gltf") == 0 || _wcsicmp(extension.c_str(), L".glb") == 0) {
        return load_gltf(path, observe, include_unused_images, options);
    }
    throw std::invalid_argument("A model source must be glTF, GLB, OBJ, FBX, PBRT, or Blender.");
}

NativeImportSource read_native_import(fs::path const& input, AssetKind kind, bool const include_dependencies, ModelImportOptions options) {
    NativeImportSource source{};
    source.path = fs::weakly_canonical(fs::absolute(input));
    std::map<fs::path, std::pair<std::string, std::uint64_t>> files;
    std::map<fs::path, fs::path>                              dependency_sources;
    auto const                                                observe = [&](fs::path const& path, std::span<std::uint8_t const> bytes) {
        auto const fingerprint = hash_asset_bytes(bytes);
        if (auto const [entry, added] = files.try_emplace(path, fingerprint, bytes.size()); !added && entry->second.first != fingerprint) {
            throw std::runtime_error("A source file changed during import: " + path_text(path));
        }
    };
    auto const extension = source.path.extension().wstring();
    if (_wcsicmp(extension.c_str(), L".blend") == 0) {
        source.payload = load_blend(
            source.path, observe, include_dependencies, options,
            [&](fs::path const& snapshot, fs::path const& actual, std::span<std::uint8_t const> bytes) {
                observe(snapshot, bytes);
                auto const [found, added] = dependency_sources.emplace(snapshot, actual);
                if (!added && found->second != actual)
                    throw std::runtime_error("Blender dependency snapshot path is ambiguous.");
            },
            [&](fs::path const& path, std::span<std::uint8_t const> bytes, std::span<std::uint8_t const> manifest) {
                observe(path, bytes);
                source.generated_files.push_back({path, std::vector<std::uint8_t>(bytes.begin(), bytes.end()),
                                                  manifest.empty() ? std::nullopt : std::optional(hash_asset_bytes(manifest))});
            });
    } else if (is_model_source(source.path)) {
        source.payload = load_model_source(source.path, observe, include_dependencies, options);
    } else {
        if (options.allow_missing_textures) {
            throw std::invalid_argument("Missing-texture recovery applies only to model imports.");
        }
        if (kind != AssetKind::Texture2D && (_wcsicmp(extension.c_str(), L".hdr") == 0 || _wcsicmp(extension.c_str(), L".pfm") == 0 ||
                                             _wcsicmp(extension.c_str(), L".exr") == 0)) {
            kind = AssetKind::EnvironmentTexture;
        } else if (kind == AssetKind::StaticMesh) {
            kind = AssetKind::Texture2D;
        }
        platform::MappedFile const input_file(source.path);
        auto const                 bytes = input_file.bytes();
        observe(source.path.filename(), bytes);
        source.payload = decode_texture_source(bytes, kind);
    }
    // Preserve legacy strict fingerprints; recovery policy is part of a recovered snapshot identity.
    std::string manifest = options.allow_missing_textures ? "allow_missing_textures 1\n" : "";
    for (auto const& [path, info] : files) {
        auto const& [hash, size] = info;
        auto const name = path_text(path);
        manifest.append(std::to_string(name.size())).append(" ").append(name).append(" ").append(hash).push_back('\n');
        auto const origin = dependency_sources.find(path);
        source.files.push_back(
            {.path = path, .fingerprint = hash, .size = size, .source = origin == dependency_sources.end() ? fs::path{} : origin->second});
    }
    source.fingerprint = hash_text(manifest);
    if (auto const* model = std::get_if<ModelSource>(&source.payload); model && tajs::diagnostics::recorder().enabled()) {
        constexpr auto label = "Asset.Import.StagedGeometryBackingBytes";
        try {
            // Bind streams and derived sections can share the same staging block.
            auto streams = model->meshes;
            for (auto const& mesh : model->mesh_sources) {
                if (mesh.canonical) {
                    for (auto const& section : mesh.canonical->indexed) {
                        streams.push_back(section.source);
                    }
                }
            }
            auto const bytes = staged_geometry_backing_bytes(streams);
            tajs::diagnostics::counter(label, static_cast<double>(bytes), "bytes", tajs::diagnostics::Category::Asset);
        } catch (std::bad_alloc const&) {
            tajs::diagnostics::counter(label, 0, "bytes", tajs::diagnostics::Category::Asset, 0, tajs::diagnostics::Status::Error);
        }
    }
    return source;
}

ModelImportOptions native_import_model_options(AssetDatabase const& database, fs::path const& source, NativeImportOptions const& options) {
    if (options.allow_missing_textures) {
        return {.allow_missing_textures = *options.allow_missing_textures};
    }
    auto const* owner =
        options.existing ? database.find(options.existing) : import_owner(database, {}, fs::weakly_canonical(fs::absolute(source)));
    return {.allow_missing_textures = owner != nullptr && owner->import_provenance && owner->import_provenance->allow_missing_textures};
}

bool has_import_snapshot(AssetDatabase const& database, AssetId id) { return snapshot_owner(database, database.find(id)) != nullptr; }

NativeImportSource read_project_import(AssetDatabase const& database, fs::path const& path, AssetKind kind,
                                       NativeImportOptions const& options) {
    auto const  model_options = native_import_model_options(database, path, options);
    auto const* selected = import_owner(database, options.existing, path);
    auto const* owner = snapshot_owner(database, selected);
    if (options.replay_snapshot && (!options.existing || options.relink || !owner))
        throw std::invalid_argument("No saved source snapshot to replay. Refresh the original or relink first.");
    if (!options.replay_snapshot) {
        auto source = read_native_import(path, kind, true, model_options);
        if (options.mode == ImportSourceMode::ProjectSource)
            capture_snapshot(source);
        return source;
    }

    auto const&     snapshot = owner->import_provenance->snapshot;
    ReplayDirectory temporary;
    auto const      input = materialize_snapshot(snapshot, temporary.root, snapshot.primary);
    auto            source = read_native_import(input, kind, true, model_options);
    if (source.files.size() != snapshot.files.size() || !std::ranges::equal(source.files, snapshot.files, [](auto const& a, auto const& b) {
            return a.path == b.path && a.fingerprint == b.fingerprint;
        }))
        throw std::runtime_error("Replaying this revision required different source files. Refresh or relink the original.");
    source.path = owner->source;
    source.snapshot = snapshot;
    source.replayed = true;
    return source;
}

static NativeImportResult stage_native_import(AssetDatabase& database, NativeImportSource source, NativeImportOptions const& options,
                                              NativeImportProposal* proposal) {
    auto const* selected = import_owner(database, options.existing, source.path);
    if (options.existing && (selected == nullptr || selected->source.empty())) {
        throw std::invalid_argument("Select an asset with an import source.");
    }
    auto*      model = std::get_if<ModelSource>(&source.payload);
    auto const importer = model == nullptr                      ? image_importer
                          : model->format == ModelFormat::Obj   ? obj_importer
                          : model->format == ModelFormat::Fbx   ? fbx_importer
                          : model->format == ModelFormat::Pbrt  ? pbrt_importer
                          : model->format == ModelFormat::Blend ? blend_importer
                                                                : gltf_importer;
    if (selected != nullptr && !options.relink && !imports_from(*selected, source.path)) {
        throw std::invalid_argument("Use Relink source to change the import locator.");
    }
    if (selected != nullptr) {
        auto const selected_is_model = selected->kind() == AssetKind::StaticMesh || selected->kind() == AssetKind::Material ||
                                       selected->kind() == AssetKind::Scene || selected->kind() == AssetKind::AnimationSet ||
                                       selected->source_key.starts_with("texture:") || selected->source_key.starts_with("environment:");
        if (selected_is_model != (model != nullptr)) {
            throw std::invalid_argument("The new source must use the original importer.");
        }
        if (model != nullptr) {
            auto const expected = selected->import_provenance                                      ? selected->import_provenance->importer
                                  : _wcsicmp(selected->source.extension().c_str(), L".obj") == 0   ? obj_importer
                                  : _wcsicmp(selected->source.extension().c_str(), L".fbx") == 0   ? fbx_importer
                                  : _wcsicmp(selected->source.extension().c_str(), L".pbrt") == 0  ? pbrt_importer
                                  : _wcsicmp(selected->source.extension().c_str(), L".blend") == 0 ? blend_importer
                                                                                                   : gltf_importer;
            if (expected != importer) {
                throw std::invalid_argument("Relinking a model must preserve its source format.");
            }
        }
        if (model == nullptr && std::get<AssetPayload>(source.payload).index() != static_cast<std::size_t>(selected->kind())) {
            throw std::invalid_argument("The new source must match the imported texture type.");
        }
    }
    auto const old = selected != nullptr ? selected->import_provenance : std::nullopt;
    bool const allow_missing = options.allow_missing_textures.value_or(
        old ? old->allow_missing_textures : model != nullptr && model->import_options.allow_missing_textures);
    if ((model != nullptr && model->import_options.allow_missing_textures != allow_missing) || (model == nullptr && allow_missing)) {
        throw std::invalid_argument(
            "The prepared source must use the selected missing-texture recovery policy; read it again with native_import_model_options.");
    }
    auto const group = old ? old->group : new_asset_id();
    auto const mode = options.mode.value_or(source.replayed && old ? old->mode : ImportSourceMode::TrackOriginal);
    auto const effective = source.path;
    if (mode == ImportSourceMode::ProjectSource && !options.project_root.empty())
        capture_snapshot(source);
    // Only the group owner carries the current input list. An earlier archive
    // remains reachable even when accepting a different upstream revision.
    auto const attach_inputs = [&](ImportProvenance& provenance) {
        if (auto const* previous = snapshot_owner(database, selected); previous && source.snapshot.files.empty())
            provenance.snapshot = previous->import_provenance->snapshot;
        else
            provenance.snapshot = source.snapshot;
        if (source.replayed && selected) {
            if (auto const* previous = snapshot_owner(database, selected))
                provenance.inputs = previous->import_provenance->inputs;
        } else if (mode != ImportSourceMode::ProjectSource) {
            for (auto const& file : source.files)
                provenance.inputs.push_back({file.path, file.fingerprint, file.size});
        }
    };
    auto const members = [&](AssetRecord const& record) {
        if (record.import_provenance) {
            return record.import_provenance->group == group;
        }
        return selected != nullptr && same_path(record.source, selected->source);
    };
    if (selected != nullptr) {
        for (auto const& record : database.records()) {
            if (!members(record) && (same_path(record.source, effective) || imports_from(record, source.path))) {
                throw std::invalid_argument("Another import group already owns the requested source.");
            }
        }
    }

    auto destination = options.destination_folder;
    if (destination) {
        *destination = destination->lexically_normal();
        if (destination->has_root_path() || std::ranges::find(*destination, fs::path("..")) != destination->end()) {
            throw std::invalid_argument("Import destination must stay inside the project library.");
        }
        if (*destination == L".") {
            destination->clear();
        } else if (!destination->empty() && !destination->has_filename()) {
            *destination = destination->parent_path();
        }
    }

    // glTF v3 preserves the native mesh before render vertex splits.
    // Blender v3 can split a shared normal image into separate frame bakes.
    // Refresh untouched bindings along with their pixels on unchanged sources.
    unsigned importer_version = 1U;
    if (model && (model->format == ModelFormat::Blend || model->format == ModelFormat::Gltf)) {
        importer_version = 3U;
    } else if (model && (model->format == ModelFormat::Obj || model->format == ModelFormat::Fbx || model->format == ModelFormat::Pbrt)) {
        importer_version = 2U;
    }
    ImportRun run{.source = effective,
                  .provenance = ImportProvenance{.group = group,
                                                 .importer = importer,
                                                 .importer_version = importer_version,
                                                 .fingerprint = source.fingerprint,
                                                 .original_source = effective,
                                                 .mode = mode,
                                                 .allow_index_matches = options.allow_index_matches || (old && old->allow_index_matches),
                                                 .allow_missing_textures = allow_missing},
                  .destination_folder = std::move(destination),
                  .refresh = options.refresh || options.existing || options.relink,
                  .mesh_import_collision = options.mesh_import_collision};

    std::optional<ImportCorrespondence> correspondence;
    if (proposal && model) {
        correspondence.emplace(*proposal, database, group, *model);
        run.plan = &*correspondence;
        run.refresh = true;
        run.provenance->allow_index_matches = false;
    }
    auto               staged = database;
    NativeImportResult result;
    if (model != nullptr) {
        result.diagnostics = model->diagnostics;
    }
    auto const keys = model != nullptr
                          ? source_objects(*model)
                          : std::unordered_set<std::string>{
                                std::holds_alternative<Texture2DAsset>(std::get<AssetPayload>(source.payload)) ? "texture" : "environment"};
    if (options.relink && std::ranges::none_of(database.records(), [&](AssetRecord const& record) {
            return members(record) && record.source_key != scene_source_key && keys.contains(record.source_key);
        })) {
        throw std::invalid_argument("The relink source has no matching objects in this import group.");
    }
    for (auto const& record : database.records()) {
        if (!members(record)) {
            continue;
        }
        if (!keys.contains(record.source_key)) {
            bool const baked_metallic_roughness = model && (model->format == ModelFormat::Fbx || model->format == ModelFormat::Obj) &&
                                                  record.source_key.starts_with("texture:derived:") &&
                                                  record.source_key.ends_with(":Metallic roughness");
            if (baked_metallic_roughness) {
                result.diagnostics.push_back("Source object missing, retained baked metallic and roughness texture " + record.name + " (" +
                                             record.source_key +
                                             "). Existing bindings still use the saved image. Assign the source channels as a texture "
                                             "expression to use refreshed inputs.");
            } else {
                result.diagnostics.push_back("Source object missing, retained " + record.name + " (" + record.source_key + ").");
            }
        }
        if (!same_path(effective, record.source) ||
            (record.import_provenance &&
             (record.import_provenance->allow_missing_textures != allow_missing || record.import_provenance->mode != mode))) {
            auto moved = record.import_provenance.value_or(*run.provenance);
            if (!record.import_provenance.has_value()) {
                moved.fingerprint.clear();
            }
            moved.original_source = effective;
            moved.mode = mode;
            moved.allow_missing_textures = allow_missing;
            staged.set_import_source(record.id, effective, std::move(moved));
        }
    }
    if (model != nullptr) {
        auto const meshes = import_model_meshes(staged, *model, run, &result.diagnostics);
        auto const environments = import_model_environments(staged, *model, run);
        auto const animation = import_model_animation(staged, *model, run);
        auto       incoming = build_model_scene(source.path, *model, meshes, environments, animation);
        if (run.plan) {
            run.provenance->import_state = run.plan->state();
        }
        attach_inputs(*run.provenance);
        auto const incoming_hash = graph_fingerprint(incoming.graph);
        if (auto const* record = staged.find(effective, scene_source_key)) {
            auto const* current = record->get<SceneAsset>();
            if (current == nullptr) {
                throw std::runtime_error("The model import group has an invalid Scene.");
            }
            // Keep the accepted wrapper name on ordinary refresh after a file rename.
            // Explicit relink and locally edited hierarchies still require the full comparison.
            auto const current_hash = graph_fingerprint(current->graph);
            if (!options.relink && !current->graph.empty() && record->import_provenance &&
                current_hash == record->import_provenance->imported_graph) {
                auto const previous = current->graph.record_at(0);
                if (!previous.parent) {
                    auto wrapper = incoming.graph.record_at(0);
                    wrapper.name = previous.name;
                    incoming.graph.replace(std::move(wrapper));
                }
            }
            auto next = *run.provenance;
            next.imported_graph = record->import_provenance ? record->import_provenance->imported_graph : std::string{};
            result.asset = record->id;
            if (!run.refresh) {
                // Keep the user-authored definition during repeat placement from an existing source.
                result.asset = record->id;
            } else if (same_imported_hierarchy(current->graph, incoming.graph)) {
                next.imported_graph = current_hash;
            } else {
                // glTF node array indices and display names are not persistent identities.
                // Replacing the graph must never reuse a removed member's override target.
                static_cast<scene::EntityWorld&>(incoming.graph) =
                    remap_graph_ids(std::move(incoming.graph), current->graph.next_entity_id, &incoming.graph.active_environment);
                result.replace_hierarchy = ImportHierarchyReplacement{.asset = record->id,
                                                                      .scene = std::move(incoming),
                                                                      .expected_document = scene_fingerprint(current->graph),
                                                                      .expected_source = source.fingerprint};
                result.diagnostics.push_back(
                    "Imported hierarchy changed. Preserve keeps existing entities; Replace assigns new entity IDs and leaves old instance overrides dormant.");
            }
            if (run.refresh) {
                staged.set_import_source(result.asset, effective, std::move(next));
            }
        } else {
            result.asset = store(staged, run, scene_source_key, utf8_stem(source.path), {}, std::move(incoming), false, incoming_hash);
        }
    } else {
        attach_inputs(*run.provenance);
        result.asset = import_image_source(staged, std::get<AssetPayload>(std::move(source.payload)), run);
    }
    std::vector<std::string> ambiguous(run.ambiguous.begin(), run.ambiguous.end());
    std::ranges::sort(ambiguous);
    for (auto const& key : ambiguous) {
        result.diagnostics.push_back("Index-only source match may be ambiguous, retained authored assignment for " + key + ".");
    }
    // Inserts already check source and name uniqueness. A fresh import
    // cannot change dependencies of pre-existing records. Reimports can.
    if (selected)
        staged.validate();
    else
        staged.validate_changes(staged.change_candidates(database));
    database = std::move(staged);
    return result;
}

bool reviewable_import(fs::path const& path) { return native_import_source_kind(path).has_value(); }

namespace {
std::string conversion_description(ModelFormat format) {
    switch (format) {
        case ModelFormat::Gltf:
            return "glTF · Metres · Y up · right-handed to left-handed (reflect Z)";
        case ModelFormat::Obj:
            return "OBJ / MTL · Unitless coordinates at native scale · V inverted · smoothing and material groups";
        case ModelFormat::Fbx:
            return "FBX · Converted to metres and Y up · pivot transforms retained · V inverted";
        case ModelFormat::Blend:
            return "Blender · Evaluated geometry at saved frame · native metres and Y up · shader inputs may be baked";
        case ModelFormat::Pbrt:
            return "PBRT v4 · Native scene scale · V converted · supported materials mapped to RGB";
    }
    throw std::invalid_argument("Unknown model format.");
}

auto source_bytes(NativeImportSource const& source, ImportSourceFile const& file, bool verify) {
    auto const generated = std::ranges::find(source.generated_files, file.path, &ImportGeneratedFile::path);
    auto const path = file.source.empty() ? source.path.parent_path() / file.path : file.source;
    if (generated != source.generated_files.end()) {
        if (verify) {
            auto current = fs::is_regular_file(path) ? std::optional(hash_asset_bytes(platform::MappedFile(path).bytes())) : std::nullopt;
            if (current != generated->input_fingerprint || hash_asset_bytes(generated->bytes) != file.fingerprint)
                throw std::runtime_error("Source manifest changed. Review again: " + path_text(file.path));
        }
        return std::uintmax_t(generated->bytes.size());
    }
    if (!fs::is_regular_file(path) || (verify && hash_asset_bytes(platform::MappedFile(path).bytes()) != file.fingerprint))
        throw std::runtime_error("Import source changed. Review again: " + path_text(path));
    return fs::file_size(path);
}

std::span<std::uint8_t const> image_bytes(AssetRecord const& record) {
    if (auto const* texture = record.get<Texture2DAsset>())
        return texture->image->bytes();
    return record.get<EnvironmentTextureAsset>()->encoded;
}

void inspect_image(AssetDatabase& catalog, NativeImportProposal& proposal, std::optional<AssetRecord> const& prior) {
    auto const      id = proposal.result.asset;
    auto&           rows = proposal.review.rows;
    auto const&     record = *catalog.find(id);
    auto const      bytes = image_bytes(record);
    auto const      size = platform::texture_image_dimensions(bytes);
    auto const      texture = record.get<Texture2DAsset>();
    auto const      kind = texture ? "Texture 2D" : "Environment";
    ImportReviewRow row{"image", std::string(kind) + " · " + record.name,
                        std::format("{} × {} px · {} bytes\n{} · {}", size.width, size.height, bytes.size(), path_text(record.folder),
                                    asset_id_string(id))};
    row.after_image = std::make_shared<ImportPreview>(platform::decode_texture_image(bytes, 128));
    row.incoming = std::format("{} × {}", size.width, size.height);
    if (prior) {
        auto const old = image_bytes(*prior);
        auto const extent = platform::texture_image_dimensions(old);
        row.before_image = std::make_shared<ImportPreview>(platform::decode_texture_image(old, 128));
        row.local = row.previous = std::format("{} × {}", extent.width, extent.height);
    }
    if (platform::is_hdr_image(bytes))
        row.detail += "\nLinear HDR · preview clamped to display range";
    for (auto user : catalog.references_to(id))
        row.detail += "\nUsed by " + catalog.find(user)->name;
    row.dependencies.push_back("file:" +
                               path_text(proposal.source.replayed ? proposal.source.snapshot.primary : proposal.source.path.filename()));
    rows.push_back(std::move(row));
    if (proposal.focus.empty())
        proposal.focus = "image";
    if (!texture)
        return;
    auto settings = *texture;
    auto choice = [&](std::string key, std::string label, std::string current, std::vector<ImportChoice> choices) {
        auto selected = proposal.decisions.contains(key) ? proposal.decisions.at(key) : current;
        rows.push_back({key, label, label + " · " + selected, std::move(choices), selected, false, false, "image"});
        return selected;
    };
    constexpr std::array color_names{"automatic", "srgb", "linear"};
    auto                 color = choice("image.color", "Color interpretation", color_names.at(static_cast<unsigned>(settings.color_space)),
                                        {{"automatic", "Automatic"}, {"srgb", "sRGB"}, {"linear", "Linear"}});
    settings.color_space = color == "srgb"     ? TextureColorSpace::SRgb
                           : color == "linear" ? TextureColorSpace::Linear
                                               : TextureColorSpace::Automatic;
    auto mips = choice("image.mips", "Generate mipmaps", settings.generate_mips ? "on" : "off", {{"on", "On"}, {"off", "Off"}});
    settings.generate_mips = mips == "on";
    review_compression(proposal, settings, "image.compression", "Compression", "image");
    if (settings.color_space != texture->color_space || settings.compression != texture->compression ||
        settings.compression_override != texture->compression_override || settings.normal_selection != texture->normal_selection ||
        settings.generate_mips != texture->generate_mips)
        catalog.replace(id, std::move(settings));
}
} // namespace

void prepare_native_import(AssetDatabase& catalog, NativeImportProposal& proposal) {
    auto const& source = proposal.source;
    auto&       review = proposal.review;
    review = {};
    proposal.result = {};
    auto const*    model = std::get_if<ModelSource>(&source.payload);
    bool const     project_source = proposal.options.mode == ImportSourceMode::ProjectSource;
    std::uintmax_t inputs = 0, geometry = 0, images = 0, retained = 0;
    for (size_t i = 0; i < source.files.size(); ++i) {
        auto const& file = source.files[i];
        auto const  size = source.replayed ? source.snapshot.files.at(i).size : source_bytes(source, file, false);
        inputs += size;
        review.rows.push_back({"file:" + path_text(file.path),
                               "Source · " + path_text(file.path),
                               std::format("{} bytes · {}\n{}\n{}", size,
                                           source.replayed  ? "Saved snapshot"
                                           : project_source ? "Retain in project"
                                                            : "Import input",
                                           file.fingerprint,
                                           std::ranges::contains(source.generated_files, file.path, &ImportGeneratedFile::path)
                                               ? "Generated manifest"
                                               : path_text(file.source.empty() ? source.path.parent_path() / file.path : file.source)),
                               {},
                               {},
                               false,
                               false,
                               "source"});
    }
    auto mesh_bytes = [](MeshAsset const& mesh) {
        return mesh.vertices.size() * sizeof(MeshVertex) + mesh.indices.size() * sizeof(std::uint32_t);
    };
    if (model) {
        for (auto const& mesh : model->meshes) {
            if (mesh) {
                geometry += mesh_bytes(*mesh);
            }
        }
        for (auto const& image : model->images) {
            images += image.image->bytes().size();
        }
        for (auto const& environment : model->environments)
            if (environment.image)
                images += environment.image->bytes().size();
    } else {
        images = inputs;
    }
    auto const* owner = import_owner(catalog, proposal.options.existing, source.path);
    if (owner && owner->import_provenance) {
        for (auto const& record : catalog.records()) {
            if (!record.import_provenance || record.import_provenance->group != owner->import_provenance->group) {
                continue;
            }
            if (auto const* mesh = record.get<StaticMeshAsset>()) {
                for (auto const& primitive : mesh->primitives) {
                    retained += mesh_bytes(*primitive.mesh);
                }
            } else if (auto const* image = record.get<Texture2DAsset>()) {
                retained += image->image->bytes().size();
            } else if (auto const* sky = record.get<EnvironmentTextureAsset>()) {
                retained += sky->encoded.size();
            }
        }
    }
    auto const peak = inputs + retained + geometry * 3 + images * 2;
    review.summary = path_text(source.path.filename());
    if (model)
        review.summary +=
            std::format(" · {} nodes · {} meshes · {} images", model->nodes.size(), model->mesh_sources.size(), model->images.size());
    if (source.replayed)
        review.summary += " · Replay saved snapshot";
    review.rows.push_back(
        {"source", "Source and storage",
         std::format(
             "{}\n{}\nSource {} B · prior geometry and images {} B · incoming geometry {} B · encoded images {} B\nEstimated staging, history and upload backing {} B. Decoded texture products are additional.",
             path_text(source.path), model ? conversion_description(model->format) : "Standalone image", inputs, retained, geometry, images,
             peak)});
    MEMORYSTATUSEX budget{};
    budget.dwLength = sizeof(budget);
    if (GlobalMemoryStatusEx(&budget) && geometry * 2 + images > budget.ullAvailPageFile) {
        review.rows.push_back({"memory", "Insufficient memory", "Release memory or reduce the import before retrying.", {}, {}, true});
    }
    if (!proposal.options.project_root.empty() &&
        fs::space(proposal.options.project_root).available < geometry + images + (project_source && !source.replayed ? inputs : 0)) {
        review.rows.push_back(
            {"disk", "Insufficient project space", "Free space before importing the source and native payloads.", {}, {}, true});
    }
    if (review.blocked()) {
        return;
    }
    auto& result = proposal.result;
    try {
        auto const previous = !model && owner ? std::optional(*owner) : std::nullopt;
        if (project_source && !proposal.options.project_root.empty())
            capture_snapshot(proposal.source);
        result = stage_native_import(catalog, source, proposal.options, &proposal);
        if (!model) {
            inspect_image(catalog, proposal, previous);
        } else {
            auto const& scene = *catalog.find(result.asset);
            review.rows.push_back({"scene", "Scene · " + scene.name, path_text(scene.folder) + "\n" + asset_id_string(scene.id)});
            for (auto id : scene.dependencies()) {
                auto const* target = catalog.find(id);
                if (!target)
                    continue;
                if (target->kind() == AssetKind::EnvironmentTexture || target->kind() == AssetKind::AnimationSet) {
                    review.rows.push_back({"member:" + asset_id_string(id),
                                           std::string(asset_kind_name(target->kind())) + " · " + target->name,
                                           target->source_key + "\n" + path_text(target->folder) + "\n" + asset_id_string(id),
                                           {},
                                           {},
                                           false,
                                           false,
                                           "scene"});
                }
            }
            if (result.replace_hierarchy) {
                auto const  choice = proposal.decisions.find("hierarchy");
                std::string affected =
                    "Keep the current Scene layout to preserve your edits. Meshes and materials can still update.\n\nReplace rebuilds the layout from the file. Existing entities get new IDs and their instance overrides stop applying.\n";
                affected += hierarchy_changes(scene.get<SceneAsset>()->graph, result.replace_hierarchy->scene.graph);
                for (auto id : catalog.references_to(result.asset)) {
                    auto const* dependent = catalog.find(id);
                    if (auto const* linked = dependent->get<SceneAsset>()) {
                        for (auto const& entity : linked->graph.records()) {
                            if (entity.composition && entity.composition->source == result.asset) {
                                if (entity.composition->overrides.empty())
                                    continue;
                                affected += std::format("\n{} / {} · {} overridden members", dependent->name, entity.name,
                                                        entity.composition->overrides.size());
                                for (auto const& member : entity.composition->overrides) {
                                    affected += "\n  Entity";
                                    for (auto const& part : member.path) {
                                        affected += "/" + std::to_string(part.entity);
                                    }
                                    for (auto const& edit : member.properties) {
                                        affected += " " + edit.property;
                                    }
                                }
                            }
                        }
                    }
                }
                review.rows.push_back({"hierarchy",
                                       "Hierarchy changed",
                                       affected,
                                       {{"preserve", "Keep current layout"}, {"replace", "Replace layout from file"}},
                                       choice == proposal.decisions.end() ? "" : choice->second,
                                       choice == proposal.decisions.end(),
                                       false});
            }
        }
        for (auto const& note : result.diagnostics) {
            if (result.replace_hierarchy && note.starts_with("Imported hierarchy changed."))
                continue;
            review.rows.push_back({"notice:" + std::to_string(review.rows.size()),
                                   note.starts_with("Source object missing") ? "Removed · retained" : "Conversion warning",
                                   note,
                                   {},
                                   {},
                                   false,
                                   true});
        }
        for (auto const& [key, value] : proposal.decisions) {
            // The CLI's --replace-imported-hierarchy is conditional on a changed hierarchy.
            if (key == "hierarchy" && value == "replace" && !result.replace_hierarchy) {
                continue;
            }
            auto const row = std::ranges::find(review.rows, key, &ImportReviewRow::key);
            if (row == review.rows.end() || !row->allows(value)) {
                review.rows.push_back({"obsolete:" + key,
                                       "Decision no longer applies",
                                       key + " · " + value + ". Retry to inspect this version.",
                                       {},
                                       {},
                                       true});
            }
        }
    } catch (std::exception const& error) {
        review.rows.push_back({"invalid", "Cannot convert source", error.what(), {}, {}, true});
    }
}

static void validate_import_inputs(NativeImportSource const& source) {
    if (source.replayed)
        return;
    if (auto const* model = std::get_if<ModelSource>(&source.payload))
        for (auto const& path : model->missing_images) {
            if (fs::is_regular_file(source.path.parent_path() / path)) {
                throw std::runtime_error("Missing image has become available. Review again: " + path_text(path));
            }
        }
    for (auto const& file : source.files)
        source_bytes(source, file, true);
}

void accept_native_import(AssetDatabase& catalog, NativeImportProposal& proposal) {
    if (proposal.review.blocked() || !proposal.result.asset) {
        throw std::invalid_argument("Resolve import problems before accepting.");
    }
    validate_import_inputs(proposal.source);
    for (auto const& row : proposal.review.rows) {
        if (row.warning && row.key.starts_with("compression:"))
            proposal.result.diagnostics.push_back(row.title + "\n" + row.detail);
    }
    if (proposal.result.replace_hierarchy) {
        if (proposal.decisions.at("hierarchy") == "replace") {
            replace_imported_hierarchy(catalog, std::move(*proposal.result.replace_hierarchy));
        }
        proposal.result.replace_hierarchy.reset();
    }
}

NativeImportResult apply_native_import(AssetDatabase& database, NativeImportSource source, NativeImportOptions const& options) {
    if (!options.project_root.empty())
        validate_import_inputs(source);
    return stage_native_import(database, std::move(source), options, nullptr);
}

void replace_imported_hierarchy(AssetDatabase& database, ImportHierarchyReplacement replacement) {
    auto const* record = database.find(replacement.asset);
    if (record == nullptr || !record->import_provenance.has_value()) {
        throw std::invalid_argument("The imported Scene is unavailable.");
    }
    auto const* source_scene = record->get<SceneAsset>();
    if (source_scene == nullptr || scene_fingerprint(source_scene->graph) != replacement.expected_document ||
        record->import_provenance->fingerprint != replacement.expected_source) {
        throw std::invalid_argument("The Scene changed after the replacement was prepared.");
    }
    auto staged = database;
    auto provenance = *record->import_provenance;
    provenance.imported_graph = graph_fingerprint(replacement.scene.graph);
    staged.replace(replacement.asset, std::move(replacement.scene));
    staged.set_import_source(replacement.asset, record->source, std::move(provenance));
    database = std::move(staged);
}
} // namespace tajs::assets
