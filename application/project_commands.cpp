#include "application/commands.h"
#include "application/options.h"

#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/assets/material_properties.h"
#include "engine/assets/native_import.h"
#include "engine/core/document_json.h"
#include "engine/project/native_project.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/components.h"
#include "engine/scene/composition.h"

#include <algorithm>
#include <format>
#include <iostream>
#include <stdexcept>

namespace tajs::application {
namespace {
void write_property_list(std::ostream& out) {
    using namespace tajs::scene;
    constexpr std::array kinds{"number", "linear_rgb", "boolean", "path"};
    constexpr std::array units{"-", "m", "cd/m2", "1/m"};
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
           "camera.near\tnumber\tm\tfalse\n"
           "camera.far\tnumber\tm\tfalse\n"
           "camera.fov\tnumber\tdegrees\tfalse\n"
           "camera.projection\tstring\t-\tfalse\n"
           "camera.aspect\tnumber\t-\tfalse\n"
           "camera.width\tnumber\tm\tfalse\n"
           "camera.height\tnumber\tm\tfalse\n"
           "camera.medium_anisotropy\tnumber\t-\tfalse\n"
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
           "environment.aerial_strength\tnumber\t-\tfalse\n"
           "environment.fog_density\tnumber\t1/m\tfalse\n"
           "environment.fog_base_height\tnumber\tm\tfalse\n"
           "environment.fog_height_falloff\tnumber\tm\tfalse\n"
           "environment.fog_range\tnumber\tm\tfalse\n"
           "light.intensity\tnumber\tcd or lx\tfalse\n"
           "light.range\tnumber\tm\tfalse\n"
           "light.inner_angle\tnumber\tdegrees\tfalse\n"
           "light.outer_angle\tnumber\tdegrees\tfalse\n"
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
        throw std::runtime_error("List render settings with --open FILE.tproject or FILE.tlevel in a project.");
    }
    scene::NativeProject const project(*descriptor_path);
    if (scene::is_native_level(source)) {
        static_cast<void>(project.read_level(source));
    }
    auto const& settings = project.descriptor().render_settings.values;
    auto const& schema = scene::render_setting_schema();
    std::cout << "setting\tvalue\tdefault\tmodified\n" << std::boolalpha;
    for (std::size_t index = 0; index < schema.size(); ++index) {
        std::cout << schema[index].key << '\t';
        std::cout << core::format_setting_value(scene::render_setting_value(settings, index)) << '\t'
                  << core::format_setting_value(schema[index].default_value) << '\t' << !scene::render_setting_is_default(settings, index)
                  << '\n';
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

void write_entities_list(std::filesystem::path const& source) {
    namespace scene = tajs::scene;
    if (!scene::is_native_project(source) && !scene::is_native_level(source)) {
        throw std::runtime_error("List entities with --open FILE.tproject or FILE.tlevel.");
    }
    auto const descriptor = scene::is_native_project(source) ? std::optional(source) : scene::find_native_project(source);
    if (!descriptor) {
        throw std::runtime_error("Listing Level entities needs the owning .tproject.");
    }
    scene::NativeProject project(*descriptor);
    auto const           opened = project.read_level(scene::is_native_project(source) ? project.startup_level() : source);
    auto const           dependencies = scene::graph_asset_references(opened.level.document);
    auto const           database = assets::AssetDatabase::from_records(project.asset_store().load_closure(dependencies));
    auto const           resolved = scene::resolve_compositions(opened.level.document, database);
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
            constexpr std::array light_names{"point-light", "spot-light", "directional-light"};
            component(true, light_names.at(static_cast<unsigned>(parts.light->kind)));
        }
        component(parts.camera.has_value(), "camera");
        component(parts.environment.has_value(), "environment");
        component(parts.collider.has_value(), "collider");
        component(parts.script.has_value(), "script");
        auto const* origin = scene::composition_origin(resolved, entity.id);
        auto const  instance = scene::composition_instance(opened.level.document, resolved, entity.id);
        if (instance != 0) {
            std::cout << '\t' << (entity.id == instance ? "linked-root" : "linked-member") << '\t' << instance << '\t';
            if (origin && !origin->path.empty()) {
                std::cout << assets::asset_id_string(origin->path.back().composition);
            } else {
                auto const& link = opened.level.document.get<scene::CompositionInstance>(instance);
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
    auto const& output = options.save_level;
    if (input.empty() || output.empty() || options.edits.empty()) {
        throw std::runtime_error("Level authoring requires --open, at least one edit, and --save-level.");
    }
    if (!scene::is_native_project(input) && !scene::is_native_level(input)) {
        throw std::runtime_error("Open a native project or level.");
    }
    auto const descriptor = scene::is_native_project(input) ? std::optional(input) : scene::find_native_project(input);
    if (!descriptor) {
        throw std::runtime_error("A native level edit needs its owning .tproject.");
    }
    auto project = std::make_unique<scene::NativeProject>(*descriptor);
    auto opened = project->read_level(scene::is_native_project(input) ? project->startup_level() : input);
    auto references = scene::graph_asset_references(opened.level.document);
    if (scene::is_native_scene(opened.path)) {
        references.push_back(opened.level.id);
    }
    auto                           database = assets::AssetDatabase::from_records(project->asset_store().load_closure(references));
    scene::ProjectAuthoringSession session;
    session.reset(std::move(project), std::make_shared<assets::AssetDatabase const>(std::move(database)));
    auto const level = session.open_level(std::move(opened));
    auto       document = *session.find_level(level)->document;
    for (auto const& edit : options.edits) {
        auto const resolved = scene::resolve_compositions(document, *session.database());
        if (auto const* property = std::get_if<scene::PropertyEdit>(&edit)) {
            auto changed = resolved.graph;
            scene::apply_property_edits(changed, std::span(property, 1U));
            scene::store_composition_edits(document, resolved, changed);
        } else {
            auto const& operation = std::get<Options::CompositionEdit>(edit);
            if (operation.operation == Options::CompositionEdit::Kind::Revert) {
                scene::revert_composition_overrides(document, *session.database(), operation.entity);
            } else {
                auto const instance = scene::composition_instance(document, resolved, operation.entity);
                if (instance == 0) {
                    throw std::invalid_argument("Select a linked Composition instance to detach.");
                }
                scene::detach_composition_instance(document, *session.database(), instance);
            }
        }
    }
    static_cast<void>(session.commit({.level = level, .document = std::move(document)}));
    static_cast<void>(session.save_level_as(level, output));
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
    auto const                 levels = project.levels();
    if (std::ranges::none_of(levels, [&](auto const& level) { return level.metadata.id == project.descriptor().startup_level; })) {
        throw std::runtime_error("The startup level could not be found in the project.");
    }
    auto const&                  store = project.asset_store();
    std::vector<assets::AssetId> roots;
    for (auto const& entry : store.entries()) {
        roots.push_back(entry.metadata.id);
    }
    for (auto const& entry : levels) {
        auto const level = project.read_level(entry.path);
        auto const references = scene::graph_asset_references(level.level.document);
        roots.insert(roots.end(), references.begin(), references.end());
    }
    auto const loaded = store.load_closure(roots);
    std::cout << document_json::Json{{"status", "passed"}, {"levels", levels.size()}, {"assets", loaded.size()}}.dump() << '\n';
}

void author_native_assets(Options const& options) {
    namespace scene = tajs::scene;
    auto                         project = std::make_unique<scene::NativeProject>(options.native_project);
    auto const&                  store = project->asset_store();
    bool const                   importing = !options.import_asset.empty() || options.import_target.has_value();
    std::vector<assets::AssetId> needed;
    for (auto const& edit : options.asset_edits) {
        needed.push_back(edit.asset);
        if (edit.texture && edit.texture->texture) {
            needed.push_back(edit.texture->texture);
        }
    }
    std::optional<scene::NativeLevelSnapshot> opened;
    if (options.place_asset) {
        if (importing || !options.asset_edits.empty() || options.save_level.empty()) {
            throw std::runtime_error("Place an existing asset with --place-asset and --save-level FILE.tlevel.");
        }
        needed.push_back(*options.place_asset);
        if (!options.capture.input.empty()) {
            opened = project->read_level(options.capture.input);
            auto const references = scene::graph_asset_references(opened->level.document);
            needed.insert(needed.end(), references.begin(), references.end());
            if (scene::is_native_scene(opened->path)) {
                needed.push_back(opened->level.id);
            }
        }
    }
    auto before = importing ? store.load_catalog() : assets::AssetDatabase::from_records(store.load_closure(needed));
    scene::ProjectAuthoringSession session;
    session.reset(std::move(project), std::make_shared<assets::AssetDatabase const>(std::move(before)));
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
        };
        auto const managed = assets::native_import_reads_managed_source(database, *source, import_options);
        auto const model_options = assets::native_import_model_options(database, *source, import_options);
        imported = assets::apply_native_import(
            database, assets::read_native_import(*source, target ? target->kind() : assets::AssetKind::StaticMesh, managed, model_options),
            import_options);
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
        if (opened) {
            auto const level = session.open_level(std::move(*opened));
            auto       document = *session.find_level(level)->document;
            scene::place_asset(document, *session.database(), *options.place_asset);
            static_cast<void>(session.commit({.level = level, .document = std::move(document)}));
            static_cast<void>(session.save_level_as(level, options.save_level));
        } else {
            auto document = scene::create_default_level();
            scene::place_asset(document, *session.database(), *options.place_asset);
            auto const level =
                session.add_level(std::move(document), tajs::editor::utf8(options.save_level.stem().wstring()), options.save_level);
            static_cast<void>(session.save({scene::DocumentKind::Level, level}));
        }
    }
    if (options.find_references) {
        std::cout << "kind\tid\tname\tpath\tentity_id\tentity\tproperty\n";
        for (auto const& reference : scene::find_project_references(session.project(), *options.find_references)) {
            auto const kind = reference.kind == scene::ProjectReferenceKind::Asset ? "asset" : "level";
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
        write_asset_row(metadata.id, metadata.scene_document ? "scene" : assets::asset_kind_name(metadata.kind), metadata.name,
                        metadata.revision, metadata.dependencies);
    }
}
} // namespace

std::optional<int> run_project_query(Options const& options, int argc) {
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
            throw std::runtime_error("--list-render-settings requires only --open FILE.tproject or FILE.tlevel.");
        }
        write_render_settings_list(options.capture.input);
        return 0;
    }
    if (options.list_entities) {
        if (argc != 4 || options.capture.input.empty()) {
            throw std::runtime_error("--list-entities requires only --open FILE.tproject or FILE.tlevel.");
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
                            !capture.ambient_occlusion || capture.screen_reflections || capture.timings || capture.warp ||
                            capture.validation;
    bool const  scripted = !options.ui_script.empty();
    bool const  importing = !options.import_asset.empty() || options.import_target.has_value();
    if ((!importing &&
         (options.managed_source || options.allow_index_matches || options.allow_missing_textures || options.replace_imported_hierarchy)) ||
        (options.import_target && !options.relink_source && !options.import_asset.empty())) {
        throw std::runtime_error("Source options require one import, reimport, or relink operation.");
    }
    if (!options.import_destination.empty() &&
        (options.import_asset.empty() || options.import_target || options.import_destination.has_root_path())) {
        throw std::invalid_argument("--import-destination requires --import-asset and a project-relative content folder.");
    }
    if (!options.initialize_project && (!options.content_roots.empty() || !options.levels_root.empty())) {
        throw std::invalid_argument("Project layout options require --init-project.");
    }
    if (options.upgrade_scenes.has_value()) {
        if (options.native_project.empty() || options.initialize_project || importing || options.place_asset || options.list_assets ||
            options.find_references || !options.asset_edits.empty() || !options.edits.empty() || !options.render_edits.empty() ||
            !capture.input.empty() || !options.save_level.empty() || scripted || rendering) {
            throw std::invalid_argument("Use --project FILE.tproject with one Scene upgrade option.");
        }
        scene::NativeProject project(options.native_project);
        auto const           upgrades = project.upgrade_scenes(*options.upgrade_scenes);
        std::cout << "source\tdestination\n";
        for (auto const& upgrade : upgrades) {
            std::cout << tsv_text(editor::utf8(upgrade.source.native())) << '\t' << tsv_text(editor::utf8(upgrade.destination.native()))
                      << '\n';
        }
        return true;
    }
    if (options.initialize_project) {
        if (options.native_project.empty() || importing || options.place_asset || options.list_assets || options.find_references ||
            !options.asset_edits.empty() || !options.edits.empty() || !options.render_edits.empty() || !capture.input.empty() ||
            !capture.capture_directory.empty() || !options.save_level.empty() || scripted || capture_options) {
            throw std::runtime_error("Use --project FILE.tproject --init-project NAME on its own.");
        }
        tajs::scene::ProjectContentLayout layout;
        if (!options.content_roots.empty()) {
            layout.content_roots = options.content_roots;
        }
        layout.levels_root = options.levels_root;
        tajs::scene::create_native_project(options.native_project, *options.initialize_project, std::move(layout));
        return true;
    }
    if (!options.native_project.empty() && !options.render_edits.empty()) {
        if (options.list_assets || options.find_references || options.place_asset || !options.asset_edits.empty() || importing ||
            !options.edits.empty() || !capture.input.empty() || !options.save_level.empty() || scripted || rendering) {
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
            (!options.place_asset && (!options.save_level.empty() || !capture.input.empty())) ||
            (!options.list_assets && !options.find_references && !importing && !options.place_asset && options.asset_edits.empty())) {
            throw std::runtime_error("Use --project FILE.tproject with asset import, listing, edits, placement, or reference lookup.");
        }
        author_native_assets(options);
        return true;
    }
    if (scripted && (!capture.capture_directory.empty() || capture_options || !options.edits.empty() || !options.save_level.empty())) {
        throw std::runtime_error("--ui-script runs the editor and requires an interactive session.");
    }
    if (!options.edits.empty() || !options.save_level.empty()) {
        if (rendering) {
            throw std::runtime_error("Property edits must be used without rendering or viewport options.");
        }
        apply_edits(options);
        return true;
    }
    return false;
}

} // namespace tajs::application
