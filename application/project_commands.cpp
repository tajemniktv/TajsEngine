#include "application/commands.h"
#include "engine/renderer/frame/frame_plan.h"
#include "application/options.h"

#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/assets/material_properties.h"
#include "engine/assets/native_import.h"
#include "engine/core/document_json.h"
#include "engine/platform/atomic_file.h"
#include "engine/platform/pfm_image.h"
#include "engine/project/native_project.h"
#include "engine/project/project_authoring_session.h"
#include "engine/renderer/transport/photon_caustics.h"
#include "engine/scene/components.h"
#include "engine/scene/glb_snapshot.h"
#include "engine/scene/scene_instances.h"

#include <algorithm>
#include <format>
#include <iostream>
#include <stdexcept>
#include <unordered_map>

namespace tajs::application {
namespace {
void write_property_list(std::ostream& out) {
    using namespace tajs::scene;
    constexpr std::array kinds{"number", "linear_rgb", "boolean", "path"};
    constexpr std::array units{"-", "m", "cd/m2", "1/m", "1/strand_radius", "degrees"};
    static_assert(std::ranges::all_of(assets::material_properties, [&](auto const& property) {
        return static_cast<unsigned>(property.kind) < kinds.size() && static_cast<unsigned>(property.unit) < units.size();
    }));
    out << "property\ttype\tunit\treset\nname\tstring\t-\tfalse\n";
    for (auto const property : local_position_properties) {
        out << property << "\tnumber\tm\tfalse\n";
    }
    for (auto const& property : static_mesh_properties) {
        out << property.key << "\tboolean\t-\ttrue\n";
    }
    for (auto const key : local_rotation_properties) {
        out << key << "\tnumber\tdegrees\tfalse\n";
    }
    for (auto const& group : {local_scale_properties, light_color_properties}) {
        for (auto const key : group) {
            out << key << "\tnumber\t-\tfalse\n";
        }
    }
    for (auto const& group : {camera_absorption_properties, camera_scattering_properties}) {
        for (auto const key : group) {
            out << key << "\tnumber\t1/m\tfalse\n";
        }
    }
    out << "visibility.visible\tboolean\t-\tfalse\n"
           "layer.active\tboolean\t-\ttrue\n"
           "layer.member\tentity\t-\ttrue\n"
           "camera.near\tnumber\tm\tfalse\n"
           "camera.far\tnumber\tm\tfalse\n"
           "camera.fov\tnumber\tdegrees\tfalse\n"
           "camera.projection\tstring\t-\tfalse\n"
           "camera.aspect\tnumber\t-\tfalse\n"
           "camera.width\tnumber\tm\tfalse\n"
           "camera.height\tnumber\tm\tfalse\n"
           "camera.medium_anisotropy\tnumber\t-\tfalse\n"
           "environment.source\tstring\t-\tfalse\n"
           "environment.color.r\tnumber\t-\tfalse\n"
           "environment.color.g\tnumber\t-\tfalse\n"
           "environment.color.b\tnumber\t-\tfalse\n"
           "environment.strength\tnumber\tcd/m2\tfalse\n"
           "environment.yaw\tnumber\tdegrees\tfalse\n"
           "environment.pitch\tnumber\tdegrees\tfalse\n"
           "environment.roll\tnumber\tdegrees\tfalse\n"
           "environment.clock.enabled\tboolean\t-\tfalse\n"
           "environment.clock.date\tstring\tYYYY-MM-DD\tfalse\n"
           "environment.clock.hours\tnumber\th\tfalse\n"
           "environment.clock.latitude\tnumber\tdegrees\tfalse\n"
           "environment.clock.longitude\tnumber\tdegrees east\tfalse\n"
           "environment.clock.utc_offset\tnumber\th\tfalse\n"
           "environment.clock.sun_lux\tnumber\tlx\tfalse\n"
           "environment.clock.moon_lux\tnumber\tlx\tfalse\n"
           "environment.clock.playing\tboolean\t-\tfalse\n"
           "environment.clock.minutes_per_second\tnumber\tmin/s\tfalse\n"
           "environment.clock.step_minutes\tnumber\tmin\tfalse\n"
           "environment.sky.rayleigh_density\tnumber\t-\tfalse\n"
           "environment.sky.mie_density\tnumber\t-\tfalse\n"
           "environment.sky.mie_anisotropy\tnumber\t-\tfalse\n"
           "environment.sky.ozone_density\tnumber\t-\tfalse\n"
           "environment.sky.multiple_scattering\tboolean\t-\tfalse\n"
           "environment.sky.observer_altitude_m\tnumber\tm\tfalse\n"
           "environment.sky.ground.r\tnumber\t-\tfalse\n"
           "environment.sky.ground.g\tnumber\t-\tfalse\n"
           "environment.sky.ground.b\tnumber\t-\tfalse\n"
           "environment.sky.cloud_coverage\tnumber\t-\tfalse\n"
           "environment.sky.cloud_height_m\tnumber\tm\tfalse\n"
           "environment.sky.cloud_drift_mps\tnumber\tm/s\tfalse\n"
           "environment.sky.star_strength\tnumber\t-\tfalse\n"
           "environment.sky.night_exposure_ev\tnumber\tEV\tfalse\n"
           "environment.aerial_strength\tnumber\t-\tfalse\n"
           "environment.fog_density\tnumber\t1/m\tfalse\n"
           "environment.fog_base_height\tnumber\tm\tfalse\n"
           "environment.fog_height_falloff\tnumber\tm\tfalse\n"
           "environment.fog_range\tnumber\tm\tfalse\n"
           "light.intensity\tnumber\tcd or lx\tfalse\n"
           "light.range\tnumber\tm\tfalse\n"
           "light.inner_angle\tnumber\tdegrees\tfalse\n"
           "light.outer_angle\tnumber\tdegrees\tfalse\n"
           "light.width\tnumber\tm\tfalse\n"
           "light.height\tnumber\tm\tfalse\n"
           "light.shape\tstring\trectangle|ellipse\tfalse\n"
           "light.casts_shadows\tboolean\t-\tfalse\n";
    for (auto const& material : assets::material_properties) {
        out << "material." << material.name << '\t' << kinds[static_cast<unsigned>(material.kind)] << '\t'
            << units[static_cast<unsigned>(material.unit)] << "\ttrue\n";
    }
}

void write_setting_schema() {
    std::cout << "key\tscopes\ttype\tdefault\tunit\tconstraint\trestart_required\tdescription\n" << std::boolalpha;
    auto const row = [](core::SettingDefinition const& value) {
        std::cout << value.key << '\t' << core::format_setting_scopes(value.scopes) << '\t' << core::setting_value_type(value) << '\t'
                  << core::format_setting_value(value.default_value) << '\t' << value.unit << '\t' << core::format_setting_constraint(value)
                  << '\t' << value.restart_required << '\t' << value.description << '\n';
    };
    for (auto const& value : tajs::editor::editor_setting_schema()) {
        row(value);
    }
    for (auto const& value : assets::derived_data_setting_schema()) {
        row(value);
    }
    for (auto const& value : tajs::scene::render_setting_schema()) {
        row(value);
    }
    for (auto const& value : tajs::scene::diagnostics_setting_schema()) {
        row(value);
    }
}

void write_render_settings_list(std::filesystem::path const& source) {
    namespace scene = tajs::scene;
    auto const descriptor_path = scene::is_native_project(source) ? std::optional(source) : scene::find_native_project(source);
    if (!descriptor_path) {
        throw std::runtime_error("List render settings with --open FILE.tproject or FILE.tscene in a project.");
    }
    scene::NativeProject const project(*descriptor_path);
    if (scene::is_native_scene(source)) {
        static_cast<void>(project.read_scene(source));
    }
    auto const&                       settings = project.descriptor().render_settings.values;
    renderer::ProjectRenderPlan const plan(settings);
    auto const&                       schema = scene::render_setting_schema();
    std::cout << "setting\tvalue\tdefault\tmodified\tinactive_reason\n" << std::boolalpha;
    for (std::size_t index = 0; index < schema.size(); ++index) {
        std::cout << schema[index].key << '\t';
        std::cout << core::format_setting_value(scene::render_setting_value(settings, index)) << '\t'
                  << core::format_setting_value(schema[index].default_value) << '\t' << !scene::render_setting_is_default(settings, index)
                  << '\t' << plan.inactive_reason(schema[index].key) << '\n';
    }
}
std::string tsv_text(std::string_view value) {
    std::string result;
    for (auto const character : value) {
        switch (character) {
            case '\\':
                result += "\\\\";
                break;
            case '\t':
                result += "\\t";
                break;
            case '\n':
                result += "\\n";
                break;
            case '\r':
                result += "\\r";
                break;
            default:
                result += character;
                break;
        }
    }
    return result;
}

void export_glb(std::filesystem::path const& source, std::filesystem::path const& destination) {
    bool const project_input = scene::is_native_project(source);
    if (!project_input && !scene::is_native_scene(source)) {
        throw std::invalid_argument("Open a .tproject or .tscene for GLB export.");
    }
    auto const descriptor = project_input ? std::optional(source) : scene::find_native_project(source);
    if (!descriptor) {
        throw std::invalid_argument("GLB export requires the Scene's owning .tproject.");
    }
    scene::NativeProject project(*descriptor);
    auto const           opened = project.read_scene(project_input ? project.startup_scene() : source);
    auto const&          graph = opened.get<assets::SceneAsset>()->graph;
    auto const           dependencies = scene::graph_asset_references(graph);
    auto const           database = assets::AssetDatabase::from_records(project.asset_store().load_closure(dependencies));
    auto const           stats = scene::export_glb_snapshot(scene::extract_render_world(graph, database), destination);
    std::cout << std::format("Wrote {} static sections, {} triangles and {} embedded images. Skipped {} non-triangle sections.\n",
                             stats.sections, stats.triangles, stats.images, stats.skipped_nontriangles);
    std::cout << "World-space snapshot with basic metallic/roughness materials. Animation, hierarchy, lights, cameras, "
                 "paint layers and advanced shading are omitted.\n";
}

void export_caustics(std::filesystem::path const& source, std::filesystem::path const& destination) {
    if (destination.extension() != L".pfm" || destination.filename().native().find(L':') != std::wstring::npos ||
        std::filesystem::exists(destination)) {
        throw std::invalid_argument("Choose a new .pfm file. Existing destinations cannot be overwritten.");
    }
    auto const opened = scene::open_scene(source);
    auto const world = scene::extract_render_world(opened.document, opened.assets);
    if (!world.camera_entity) {
        throw std::invalid_argument("Caustic export requires a Scene camera.");
    }
    renderer::CausticSettings const settings;
    auto const                      result = renderer::capture_photon_caustics(world, settings);
    auto const                      bytes = platform::encode_pfm(result.image);
    platform::write_atomic_file(
        destination,
        [&](std::ostream& out) { out.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size())); },
        platform::FilePublication::CreateNew);
    std::cout << std::format("Wrote {}x{} linear RGB caustics for light {} and camera {}. Radius {} m, event limit {}, seed {}.\n",
                             result.image.width, result.image.height, result.light, world.camera_entity, settings.radius_m,
                             settings.max_specular_events, settings.seed)
              << std::format("Sections: {} specular, {} diffuse, {} unsupported (opaque blockers).\n", result.specular_sections,
                             result.receiver_sections, result.unsupported_sections)
              << std::format("Photons: {} launched, {} deposited, {} truncated, {} unsupported paths.\n", result.launched, result.deposited,
                             result.truncated, result.unsupported_paths)
              << std::format("RGB flux: launched ({}, {}, {}), deposited ({}, {}, {}).\n", result.launched_flux[0], result.launched_flux[1],
                             result.launched_flux[2], result.deposited_flux[0], result.deposited_flux[1], result.deposited_flux[2]);
}

void write_entities_list(std::filesystem::path const& source) {
    namespace scene = tajs::scene;
    if (!scene::is_native_project(source) && !scene::is_native_scene(source)) {
        throw std::runtime_error("List entities with --open FILE.tproject or FILE.tscene.");
    }
    auto const descriptor = scene::is_native_project(source) ? std::optional(source) : scene::find_native_project(source);
    if (!descriptor) {
        throw std::runtime_error("Listing Scene entities needs the owning .tproject.");
    }
    scene::NativeProject project(*descriptor);
    auto const           opened = project.read_scene(scene::is_native_project(source) ? project.startup_scene() : source);
    auto const           dependencies = scene::graph_asset_references(opened.get<assets::SceneAsset>()->graph);
    auto const           database = assets::AssetDatabase::from_records(project.asset_store().load_closure(dependencies));
    auto const           resolved = scene::resolve_scene_instances(opened.get<assets::SceneAsset>()->graph, database);
    std::cout << "id\tparent\tname\tcomponents\torigin\tinstance\tsource\tpath\n";
    for (auto const id : resolved.graph.entities()) {
        auto const entity = resolved.graph.record(id);
        std::cout << entity.id << '\t' << entity.parent << '\t' << tsv_text(entity.name) << '\t';
        std::string_view separator;
        auto const       component = [&](bool present, std::string_view name) {
            if (present) {
                std::cout << separator << name;
                separator = ",";
            }
        };
        auto const& parts = entity.components;
        component(parts.static_mesh.has_value(), "static-mesh");
        component(parts.animation_player.has_value(), "animation-player");
        component(parts.animation_node.has_value(), "animation-node");
        if (parts.light) {
            constexpr std::array light_names{"point-light", "spot-light", "directional-light", "area-light"};
            component(true, light_names.at(static_cast<unsigned>(parts.light->kind)));
        }
        component(parts.camera.has_value(), "camera");
        component(parts.environment.has_value(), "environment");
        component(parts.collider.has_value(), "collider");
        component(parts.script.has_value(), "script");
        component(parts.data_layer.has_value(), "data-layer");
        component(parts.particle_emitter.has_value(), "particle-emitter");
        component(parts.cloth_panel.has_value(), "cloth-panel");
        component(parts.layer_membership.has_value(), "layer-membership");
        auto const* origin = scene::scene_origin(resolved, entity.id);
        auto const  instance = scene::scene_instance(opened.get<assets::SceneAsset>()->graph, resolved, entity.id);
        if (instance != 0) {
            std::cout << '\t' << (entity.id == instance ? "linked-root" : "linked-member") << '\t' << instance << '\t';
            if (origin && !origin->path.empty()) {
                std::cout << assets::asset_id_string(origin->path.back().composition);
            } else {
                auto const& link = opened.get<assets::SceneAsset>()->graph.get<scene::LinkedSceneInstance>(instance);
                std::cout << assets::asset_id_string(link.source);
            }
            std::cout << '\t';
            separator = {};
            if (origin) {
                for (auto const& key : origin->path) {
                    std::cout << separator << assets::asset_id_string(key.composition) << ':' << key.entity;
                    separator = "/";
                }
            }
        } else {
            std::cout << "\tlocal\t\t\t";
        }
        std::cout << '\n';
    }
}

void apply_edits(Options const& options) {
    namespace scene = tajs::scene;
    auto const& input = options.capture.input;
    auto const& output = options.save_scene;
    if (input.empty() || output.empty() || options.edits.empty()) {
        throw std::runtime_error("Scene authoring requires --open, at least one edit, and --save-scene.");
    }
    if (!scene::is_native_project(input) && !scene::is_native_scene(input)) {
        throw std::runtime_error("Open a native project or Scene.");
    }
    auto const descriptor = scene::is_native_project(input) ? std::optional(input) : scene::find_native_project(input);
    if (!descriptor) {
        throw std::runtime_error("A Scene edit needs its owning .tproject.");
    }
    auto                           project = std::make_unique<scene::NativeProject>(*descriptor);
    auto const                     path = scene::is_native_project(input) ? project->startup_scene() : input;
    scene::ProjectAuthoringSession session;
    session.reset(std::move(project));
    auto const level = session.open_scene(path);
    auto       document = *session.find_scene(level)->document;
    for (auto const& edit : options.edits) {
        auto const resolved = scene::resolve_scene_instances(document, *session.database());
        if (auto const* property = std::get_if<scene::PropertyEdit>(&edit)) {
            auto changed = resolved.graph;
            scene::apply_property_edits(changed, std::span(property, 1U));
            scene::store_scene_edits(document, resolved, changed);
        } else {
            auto const& operation = std::get<Options::InstanceEdit>(edit);
            if (operation.operation == Options::InstanceEdit::Kind::Revert) {
                scene::revert_scene_overrides(document, *session.database(), operation.entity);
            } else {
                auto const instance = scene::scene_instance(document, resolved, operation.entity);
                if (instance == 0) {
                    throw std::invalid_argument("Select a linked Scene instance to detach.");
                }
                scene::detach_scene_instance(document, *session.database(), instance);
            }
        }
    }
    static_cast<void>(session.commit({.scene = level, .document = std::move(document)}));
    static_cast<void>(session.save_scene_as(level, output));
}

void apply_project_render_edits(Options const& options) {
    namespace scene = tajs::scene;
    scene::ProjectAuthoringSession session;
    session.reset(std::make_unique<scene::NativeProject>(options.native_project), std::make_shared<assets::AssetDatabase const>());
    auto settings = session.settings();
    for (auto const& edit : options.render_edits) {
        auto const text = edit.value ? std::optional<std::string_view>(*edit.value) : std::nullopt;
        if (edit.diagnostics)
            scene::edit_diagnostics_setting(settings.diagnostics, edit.property, text);
        else
            scene::edit_render_setting(settings.values, edit.property, text);
    }
    static_cast<void>(session.commit({.settings = std::move(settings)}));
    static_cast<void>(session.save(session.settings_document().value()));
}

void write_asset_row(assets::AssetId id, std::string_view const kind, std::string_view const name, std::uint64_t const revision,
                     std::span<assets::AssetId const> dependencies) {
    std::cout << assets::asset_id_string(id) << '\t' << kind << '\t' << name << '\t' << revision << '\t';
    std::string_view separator;
    for (auto const dependency : dependencies) {
        std::cout << separator << assets::asset_id_string(dependency);
        separator = ",";
    }
    std::cout << '\n';
}
void validate_project(std::filesystem::path const& path) {
    if (!scene::is_native_project(path)) {
        throw std::invalid_argument("Expected a .tproject file.");
    }
    scene::NativeProject const project(path);
    auto const                 levels = project.scenes();
    if (project.descriptor().startup_scene &&
        std::ranges::none_of(levels, [&](auto const& level) { return level.metadata.id == project.descriptor().startup_scene; })) {
        throw std::runtime_error("The startup Scene could not be found in the project.");
    }
    auto const&                  store = project.asset_store();
    std::vector<assets::AssetId> roots;
    for (auto const& entry : store.entries()) {
        roots.push_back(entry.metadata.id);
    }
    auto const loaded = store.load_closure(roots);
    std::cout << document_json::Json{{"status", "passed"}, {"scenes", levels.size()}, {"assets", loaded.size()}}.dump() << '\n';
}

// Re-evaluate the texture import stage from the retained encoded images.
// A model refresh would also rewrite meshes, materials and scene hierarchies.
std::size_t reimport_textures(scene::NativeProject& project) {
    using namespace assets;
    auto                                                   database = project.asset_store().load_catalog();
    std::unordered_map<AssetId, TextureGroup, AssetIdHash> groups;
    auto const                                             preserve = [&](AssetTextureBinding const& binding) {
        if (binding.texture)
            groups[binding.texture] = TextureGroup::Preserve;
        if (binding.metallic_roughness && binding.metallic_roughness->metallic_texture)
            groups[binding.metallic_roughness->metallic_texture] = TextureGroup::Preserve;
    };
    for (auto const& record : database.records()) {
        if (auto const* material = record.get<MaterialAsset>()) {
            for (std::size_t slot = 0; slot < material->textures.size(); ++slot) {
                auto const& binding = material->textures[slot];
                // Packing policy applies to the product, not its scalar inputs.
                if (binding.metallic_roughness)
                    preserve(binding);
                else if (binding.texture)
                    include_texture_usage(groups[binding.texture], material->surface, slot);
            }
        } else if (auto const* instance = record.get<MaterialInstanceAsset>()) {
            // Inherited texture bindings can acquire alpha coverage via a scalar override.
            for (auto const& binding : instance->overrides.textures)
                preserve(binding);
            auto const* parent = database.find(instance->parent);
            while (parent) {
                if (auto const* base = parent->get<MaterialAsset>()) {
                    for (auto const& binding : base->textures)
                        preserve(binding);
                    break;
                }
                auto const* next = parent->get<MaterialInstanceAsset>();
                parent = next ? database.find(next->parent) : nullptr;
            }
        }
    }
    std::vector<NativeAssetWrite> writes;
    for (auto const& [id, group] : groups) {
        auto const* record = database.find(id);
        if (!record || !record->import_provenance)
            continue;
        auto const& previous = *record->get<Texture2DAsset>();
        auto        texture = previous;
        apply_texture_import_policy(texture, group);
        if (texture.compression != previous.compression || texture.group != previous.group) {
            auto const revision = record->revision;
            database.replace(id, std::move(texture));
            writes.push_back({*database.find(id), revision, {}});
        }
    }
    if (!writes.empty())
        project.write(writes);
    return writes.size();
}

void author_native_assets(Options const& options) {
    namespace scene = tajs::scene;
    auto       project = std::make_unique<scene::NativeProject>(options.native_project);
    bool const importing = !options.import_asset.empty() || options.import_target.has_value();
    if (options.place_asset && (importing || !options.asset_edits.empty() || options.save_scene.empty()))
        throw std::runtime_error("Place an existing asset with --place-asset and --save-scene FILE.tscene.");
    if (options.reimport_textures) {
        auto const count = reimport_textures(*project);
        std::cout << std::format("Updated {} imported textures.\n", count);
        return;
    }
    scene::ProjectAuthoringSession session;
    session.reset(std::move(project));
    auto                       database = *session.database();
    assets::NativeImportResult imported;
    if (importing) {
        auto const*                          target = options.import_target ? database.find(*options.import_target) : nullptr;
        auto const&                          project = *session.project();
        std::optional<std::filesystem::path> destination_folder;
        if (!options.import_destination.empty()) {
            destination_folder = project.asset_store().asset_folder(project.path().parent_path() / options.import_destination);
        }
        auto const* source = &options.import_asset;
        if (target != nullptr) {
            if (target->source.empty()) {
                throw std::invalid_argument("Select an asset with an import source.");
            }
            if (source->empty()) {
                source = &target->source;
            }
        } else if (options.import_target.has_value()) {
            throw std::invalid_argument("Select an asset with an import source.");
        }
        assets::NativeImportOptions const import_options{
            .project_root = project.path().parent_path(),
            .existing = options.import_target.value_or(assets::AssetId{}),
            .mode = options.managed_source ? std::optional(assets::ImportSourceMode::Managed) : std::nullopt,
            .refresh = true,
            .relink = options.relink_source,
            .allow_index_matches = options.allow_index_matches,
            .allow_missing_textures = options.allow_missing_textures ? std::optional(true) : std::nullopt,
            .destination_folder = std::move(destination_folder),
            .mesh_import_collision = project.descriptor().mesh_import_collision,
        };
        auto const managed = assets::native_import_reads_managed_source(database, *source, import_options);
        auto const model_options = assets::native_import_model_options(database, *source, import_options);
        auto decoded = assets::read_native_import(*source, target ? target->kind() : assets::AssetKind::StaticMesh, managed, model_options);
        if (assets::reviewable_import(*source)) {
            assets::NativeImportProposal proposal{};
            proposal.options = import_options;
            proposal.source = std::move(decoded);
            proposal.decisions = options.import_decisions;
            if (options.replace_imported_hierarchy) {
                if (auto decision = proposal.decisions.find("hierarchy");
                    decision != proposal.decisions.end() && decision->second != "replace") {
                    throw std::invalid_argument("Conflicting hierarchy decisions.");
                }
                proposal.decisions["hierarchy"] = "replace";
            }
            assets::prepare_native_import(database, proposal);
            if (options.inspect_import || proposal.review.blocked()) {
                std::cout << proposal.review.summary << '\n';
                for (auto const& row : proposal.review.rows) {
                    auto& stream = row.blocking ? std::cerr : std::cout;
                    if (!options.inspect_import && !row.blocking) {
                        continue;
                    }
                    stream << (row.blocking ? "Blocked" : "Review") << " [" << row.key << "] " << row.title << "\n" << row.detail << "\n";
                    auto print_choices = [&](auto const& choices) {
                        for (auto const& choice : choices) {
                            stream << "  " << choice.value << "  " << choice.label << '\n';
                        }
                    };
                    print_choices(row.choices);
                    if (row.targets) {
                        print_choices(*row.targets);
                    }
                }
            }
            if (options.inspect_import) {
                return;
            }
            assets::accept_native_import(database, proposal);
            imported = std::move(proposal.result);
        } else {
            if (options.inspect_import || !options.import_decisions.empty()) {
                throw std::invalid_argument("Review requires glTF or GLB.");
            }
            imported = assets::apply_native_import(database, std::move(decoded), import_options);
        }
        if (imported.replace_hierarchy) {
            if (options.replace_imported_hierarchy) {
                assets::replace_imported_hierarchy(database, std::move(*imported.replace_hierarchy));
            } else {
                imported.diagnostics.emplace_back(
                    "Kept the existing composition hierarchy. Use --replace-imported-hierarchy to replace it.");
            }
        }
    }
    for (auto const& edit : options.asset_edits) {
        scene::apply_asset_edit(database, edit);
    }
    if (importing || !options.asset_edits.empty()) {
        static_cast<void>(session.commit({.database = std::make_shared<assets::AssetDatabase const>(std::move(database))}));
        static_cast<void>(session.save_all());
    }
    for (auto const& note : imported.diagnostics) {
        std::cerr << note << '\n';
    }
    if (imported.asset) {
        std::cout << "imported\t" << assets::asset_id_string(imported.asset) << '\n';
    }

    if (options.place_asset) {
        if (!options.capture.input.empty()) {
            auto const level = session.open_scene(options.capture.input);
            auto       document = *session.find_scene(level)->document;
            scene::place_asset(document, *session.database(), *options.place_asset);
            static_cast<void>(session.commit({.scene = level, .document = std::move(document)}));
            static_cast<void>(session.save_scene_as(level, options.save_scene));
        } else {
            auto document = scene::create_default_scene();
            scene::place_asset(document, *session.database(), *options.place_asset);
            auto const level =
                session.add_scene(std::move(document), tajs::editor::utf8(options.save_scene.stem().wstring()), options.save_scene);
            static_cast<void>(session.save({scene::DocumentKind::Scene, level}));
        }
    }
    if (options.find_references) {
        std::cout << "kind\tid\tname\tpath\tentity_id\tentity\tproperty\n";
        for (auto const& reference : scene::find_project_references(session.project(), *options.find_references)) {
            auto const kind = reference.kind == scene::ProjectReferenceKind::Asset ? "asset" : "scene";
            std::cout << kind << '\t' << assets::asset_id_string(reference.owner) << '\t' << reference.name << '\t'
                      << tajs::editor::utf8(reference.path.generic_wstring()) << '\t';
            if (reference.entity) {
                std::cout << reference.entity;
            }
            std::cout << '\t' << reference.entity_name << '\t' << reference.property << '\n';
        }
    }
    if (!options.list_assets) {
        return;
    }
    std::cout << "id\tkind\tname\trevision\tdependencies\n";
    for (auto const& entry : session.project()->asset_store().entries()) {
        auto const& metadata = entry.metadata;
        write_asset_row(metadata.id, assets::asset_kind_name(metadata.kind), metadata.name, metadata.revision, metadata.dependencies);
    }
}
} // namespace

std::optional<int> run_project_query(Options const& options, int argc) {
    if (!options.export_caustics.empty()) {
        if (argc != 5 || options.capture.input.empty()) {
            throw std::invalid_argument("Use --open FILE.tproject or FILE.tscene with --export-caustics NEW_FILE.pfm only.");
        }
        export_caustics(options.capture.input, options.export_caustics);
        return 0;
    }
    if (!options.export_glb.empty()) {
        if (argc != 5 || options.capture.input.empty()) {
            throw std::invalid_argument("Use --open FILE.tproject or FILE.tscene with --export-glb NEW_FILE.glb only.");
        }
        export_glb(options.capture.input, options.export_glb);
        return 0;
    }
    if (options.validate_project) {
        if (argc != 4 || options.native_project.empty()) {
            throw std::invalid_argument("Use --validate-project --project FILE.tproject as a standalone command.");
        }
        validate_project(options.native_project);
        return 0;
    }
    if (options.list_properties) {
        if (argc != 2) {
            throw std::runtime_error("--list-properties is a standalone command.");
        }
        write_property_list(std::cout);
        return 0;
    }
    if (options.list_setting_schema) {
        if (argc != 2) {
            throw std::runtime_error("--list-setting-schema is a standalone command.");
        }
        write_setting_schema();
        return 0;
    }
    if (options.list_render_settings) {
        if (argc != 4 || options.capture.input.empty()) {
            throw std::runtime_error("--list-render-settings requires only --open FILE.tproject or FILE.tscene.");
        }
        write_render_settings_list(options.capture.input);
        return 0;
    }
    if (options.list_entities) {
        if (argc != 4 || options.capture.input.empty()) {
            throw std::runtime_error("--list-entities requires only --open FILE.tproject or FILE.tscene.");
        }
        write_entities_list(options.capture.input);
        return 0;
    }
    return std::nullopt;
}

bool run_project_command(Options const& options) {
    auto const& capture = options.capture;
    bool const  capture_options = has_capture_options(capture);
    bool const  rendering = capture_options || !capture.capture_directory.empty() || !capture.gpu_frustum_culling ||
                            !capture.ambient_occlusion || capture.screen_reflections || capture.timings || capture.validation;
    bool const  scripted = !options.ui_script.empty();
    bool const  importing = !options.import_asset.empty() || options.import_target.has_value() || options.reimport_textures;
    if ((options.inspect_import || !options.import_decisions.empty()) && (!importing || options.reimport_textures)) {
        throw std::invalid_argument("Review options require an import, reimport or relink.");
    }
    if (options.reimport_textures &&
        (!options.import_asset.empty() || options.import_target || options.managed_source || options.allow_index_matches ||
         options.allow_missing_textures || options.replace_imported_hierarchy || options.list_assets || options.find_references ||
         options.place_asset || !options.asset_edits.empty()))
        throw std::invalid_argument("Use --reimport-textures by itself with --project.");
    if ((!importing &&
         (options.managed_source || options.allow_index_matches || options.allow_missing_textures || options.replace_imported_hierarchy)) ||
        (options.import_target && !options.relink_source && !options.import_asset.empty())) {
        throw std::runtime_error("Source options require one import, reimport, or relink operation.");
    }
    if (!options.import_destination.empty() &&
        (options.import_asset.empty() || options.import_target || options.import_destination.has_root_path())) {
        throw std::invalid_argument("--import-destination requires --import-asset and a project-relative content folder.");
    }
    if (!options.initialize_project && !options.content_roots.empty()) {
        throw std::invalid_argument("Project layout options require --init-project.");
    }
    if (options.initialize_project) {
        if (options.native_project.empty() || importing || options.place_asset || options.list_assets || options.find_references ||
            !options.asset_edits.empty() || !options.edits.empty() || !options.render_edits.empty() || !capture.input.empty() ||
            !capture.capture_directory.empty() || !options.save_scene.empty() || scripted || capture_options) {
            throw std::runtime_error("Use --project FILE.tproject --init-project NAME on its own.");
        }
        tajs::scene::ProjectContentLayout layout;
        if (!options.content_roots.empty()) {
            layout.content_roots = options.content_roots;
        }

        tajs::scene::create_native_project(options.native_project, *options.initialize_project, std::move(layout));
        return true;
    }
    if (!options.native_project.empty() && !options.render_edits.empty()) {
        if (options.list_assets || options.find_references || options.place_asset || !options.asset_edits.empty() || importing ||
            !options.edits.empty() || !capture.input.empty() || !options.save_scene.empty() || scripted || rendering) {
            throw std::runtime_error("Edit project render settings with --project FILE.tproject and render setting edits.");
        }
        apply_project_render_edits(options);
        return true;
    }
    if (!options.render_edits.empty()) {
        throw std::runtime_error("Render setting edits require --project FILE.tproject.");
    }
    if (options.list_assets || options.find_references || importing || options.place_asset || !options.asset_edits.empty() ||
        !options.native_project.empty()) {
        if (options.native_project.empty() || scripted || capture_options || !capture.capture_directory.empty() || !options.edits.empty() ||
            (!options.place_asset && (!options.save_scene.empty() || !capture.input.empty())) ||
            (!options.list_assets && !options.find_references && !importing && !options.place_asset && options.asset_edits.empty())) {
            throw std::runtime_error("Use --project FILE.tproject with asset import, listing, edits, placement, or reference lookup.");
        }
        author_native_assets(options);
        return true;
    }
    if (scripted && (!capture.capture_directory.empty() || capture_options || !options.edits.empty() || !options.save_scene.empty())) {
        throw std::runtime_error("--ui-script runs the editor and requires an interactive session.");
    }
    if (!options.edits.empty() || !options.save_scene.empty()) {
        if (rendering) {
            throw std::runtime_error("Property edits must be used without rendering or viewport options.");
        }
        apply_edits(options);
        return true;
    }
    return false;
}

} // namespace tajs::application
