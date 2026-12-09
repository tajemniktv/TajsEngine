#include <iostream>

#include "tajs_build_identity.h"
#include "editor/editor.h"
#include "editor/diagnostics/diagnostics.h"
#include "engine/core/diagnostics/session.h"
#include "engine/platform/diagnostics/clock.h"
#include "engine/platform/diagnostics/artifact_identity.h"
#include "engine/platform/diagnostics/failure_bundle.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/diagnostics/gpu_counters.h"
#include "engine/graphics/diagnostics/vendor_telemetry.h"
#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/assets/native_import.h"
#include "engine/core/log.h"
#include "engine/core/document_json.h"
#include "engine/platform/atomic_file.h"
#include "engine/scene/authoring.h"
#include "engine/scene/components.h"
#include "engine/scene/composition.h"
#include "engine/assets/material_properties.h"
#include "engine/project/native_project.h"
#include "engine/project/project_authoring_session.h"
#include "tools/capture/capture.h"

#include <charconv>
#include <chrono>
#include <stdexcept>
#include <format>
#include <string_view>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <optional>
#include <algorithm>
#include <span>
#include <variant>

namespace {
namespace core = tajs::core;
namespace assets = tajs::assets;
using namespace tajs::renderer;

void open_application_log(bool const validation) noexcept {
    try {
        auto const time = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
        auto const name = std::format(L"TajsEngine-{:%Y%m%dT%H%M%S}Z-{}.log", time, GetCurrentProcessId());
        auto const destination = tajs::editor::editor_preferences_path().parent_path() / L"logs" / name;
        core::open_log(destination, validation ? core::LogLevel::Debug : core::LogLevel::Info);
    } catch (...) {
        // The editor and command line remain usable without a writable log.
    }
}

struct Options {
    struct CompositionEdit {
        enum class Kind { Revert, Detach };
        Kind                  operation;
        tajs::scene::EntityId entity;
    };
    using EntityEdit = std::variant<tajs::scene::PropertyEdit, CompositionEdit>;

    tajs::capture::CaptureOptions                                          capture;
    std::vector<EntityEdit>                                                edits;
    std::filesystem::path                                                  save_level;
    std::filesystem::path                                                  ui_script;
    bool                                                                   help = false;
    bool                                                                   list_properties = false;
    bool                                                                   list_entities = false;
    bool                                                                   list_render_settings = false;
    bool                                                                   list_diagnostics_settings = false;
    bool                                                                   diagnostics_info = false;
    std::filesystem::path                                                  diagnostics_session;
    std::filesystem::path                                                  diagnostics_ags_library;
    std::optional<std::pair<std::filesystem::path, std::filesystem::path>> diagnostics_compare;
    unsigned                                                               diagnostics_duration_ms = 0;
    std::map<std::string, std::string, std::less<>>                        diagnostics_context;
    bool                                                                   list_setting_schema = false;
    bool                                                                   graphics_info = false;
    std::filesystem::path                                                  import_asset;
    std::filesystem::path                                                  import_destination;
    std::optional<assets::AssetId>                                         import_target;
    bool                                                                   relink_source = false;
    bool                                                                   managed_source = false;
    bool                                                                   allow_index_matches = false;
    bool                                                                   allow_missing_textures = false;
    bool                                                                   replace_imported_hierarchy = false;
    std::filesystem::path                                                  native_project;
    std::optional<std::string>                                             initialize_project;
    std::vector<std::filesystem::path>                                     content_roots;
    std::filesystem::path                                                  levels_root;
    std::optional<assets::AssetId>                                         place_asset;
    std::optional<assets::AssetId>                                         find_references;

    std::vector<tajs::scene::AssetEdit> asset_edits;

    struct RenderEdit {
        std::string                property;
        std::optional<std::string> value;
        bool                       diagnostics = false;
    };

    std::vector<RenderEdit> render_edits;
    bool                    list_assets = false;
};

template <class Number> Number parse_ascii_number(std::wstring_view value, char const* error) {
    if (value.starts_with(L'+')) {
        value.remove_prefix(1);
    }
    if (value.empty() || value.find_first_not_of(L"0123456789.-+eE") != std::wstring_view::npos) {
        throw std::runtime_error(error);
    }
    std::string text;
    text.reserve(value.size());
    for (wchar_t const character : value) {
        text.push_back(static_cast<char>(character));
    }
    Number     number{};
    auto const end = text.data() + text.size();
    if (auto const result = std::from_chars(text.data(), end, number); result.ec != std::errc{} || result.ptr != end) {
        throw std::runtime_error(error);
    }
    return number;
}

unsigned positive_number(std::wstring_view const value, unsigned maximum, char const* name) {
    if (value.empty() || value.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
        throw std::runtime_error(std::format("{} must be a positive integer.", name));
    }
    std::wstring const number(value);
    auto const         result = std::wcstoul(number.c_str(), nullptr, 10);
    if (result == 0 || result > maximum) {
        throw std::runtime_error(std::format("{} must be between 1 and {}.", name, maximum));
    }
    return static_cast<unsigned>(result);
}

tajs::scene::EntityId entity_id(std::wstring_view const value) {
    auto const id = parse_ascii_number<tajs::scene::EntityId>(value, "Entity ID must be a nonzero decimal integer.");
    if (id == 0) {
        throw std::runtime_error("Entity ID must be a nonzero decimal integer.");
    }
    return id;
}

bool parse_diagnostics_option(std::wstring_view flag, int& index, int argc, wchar_t** argv, Options& options) {
    if (flag == L"--diagnostics-info") {
        options.diagnostics_info = true;
    } else if (flag == L"--list-diagnostics-settings") {
        options.list_diagnostics_settings = true;
    } else if (flag == L"--diagnostics-session" || flag == L"--diagnostics-ags-info") {
        if (++index == argc || !argv[index][0] || std::wstring_view(argv[index]).starts_with(L"--")) {
            throw std::runtime_error("Expected a path after a diagnostics option.");
        }
        if (flag == L"--diagnostics-session")
            options.diagnostics_session = argv[index];
        else
            options.diagnostics_ags_library = argv[index];
    } else if (flag == L"--diagnostics-duration-ms") {
        if (++index == argc)
            throw std::runtime_error("Expected a diagnostics duration in milliseconds.");
        options.diagnostics_duration_ms = positive_number(argv[index], 86400000, "Diagnostics duration");
    } else if (flag == L"--diagnostics-context") {
        if (++index == argc)
            throw std::runtime_error("Expected KEY=VALUE after --diagnostics-context.");
        auto       value = tajs::editor::utf8(argv[index]);
        auto const equal = value.find('=');
        if (equal == std::string::npos || equal == 0 || equal + 1 == value.size())
            throw std::runtime_error("Diagnostics context requires KEY=VALUE.");
        auto const key = value.substr(0, equal);
        if (key != "cache_state" && key != "phase" && key != "background") {
            throw std::runtime_error("Declared diagnostics context accepts cache_state, phase or background.");
        }
        if (!options.diagnostics_context.emplace(key, value.substr(equal + 1)).second)
            throw std::runtime_error("Duplicate diagnostics context key.");
    } else if (flag == L"--diagnostics-compare") {
        if (index + 2 >= argc)
            throw std::runtime_error("Expected two saved sessions after --diagnostics-compare.");
        auto first = std::filesystem::path(argv[++index]);
        auto second = std::filesystem::path(argv[++index]);
        options.diagnostics_compare = std::pair(std::move(first), std::move(second));
    } else {
        return false;
    }
    return true;
}

Options parse_options(int argc, wchar_t** argv) {
    Options options;
    auto&   capture = options.capture;
    for (int index = 1; index < argc; ++index) {
        std::wstring_view const option(argv[index]);
        auto                    flag = option;
        if (option == L"--scene") {
            flag = L"--open";
        }
        if (option == L"--save-scene") {
            flag = L"--save-level";
        }
        if (parse_diagnostics_option(flag, index, argc, argv, options)) {
            continue;
        }
        if (flag == L"--open" || flag == L"--capture-dir" || flag == L"--capture-report" || flag == L"--save-level" ||
            flag == L"--ui-script" || flag == L"--import-asset" || flag == L"--import-destination" || flag == L"--project") {
            if (++index == argc || std::wstring_view(argv[index]).starts_with(L"--") || !argv[index][0]) {
                throw std::runtime_error("Expected a path after a file or directory option.");
            }
            if (flag == L"--open") {
                capture.input = argv[index];
            } else if (flag == L"--capture-dir") {
                capture.capture_directory = argv[index];
            } else if (flag == L"--capture-report") {
                capture.report_path = argv[index];
            } else if (flag == L"--ui-script") {
                options.ui_script = argv[index];
            } else if (flag == L"--import-asset") {
                options.import_asset = argv[index];
            } else if (flag == L"--import-destination") {
                if (!options.import_destination.empty()) {
                    throw std::invalid_argument("Specify one import destination.");
                }
                options.import_destination = argv[index];
            } else if (flag == L"--project") {
                options.native_project = argv[index];
            } else {
                options.save_level = argv[index];
            }
        } else if (flag == L"--init-project") {
            if (++index == argc) {
                throw std::runtime_error("--init-project requires a project name.");
            }
            options.initialize_project = tajs::editor::utf8(argv[index]);
        } else if (flag == L"--content-root" || flag == L"--levels-root") {
            if (++index == argc || std::wstring_view(argv[index]).starts_with(L"--") || !argv[index][0]) {
                throw std::runtime_error("Expected a relative directory after the project layout option.");
            }
            if (flag == L"--content-root") {
                options.content_roots.emplace_back(argv[index]);
            } else if (options.levels_root.empty()) {
                options.levels_root = argv[index];
            } else {
                throw std::invalid_argument("Specify one Levels root.");
            }
        } else if (flag == L"--reimport-asset" || flag == L"--relink-source") {
            bool const relink = flag == L"--relink-source";
            if (argc - index <= (relink ? 2 : 1) || options.import_target) {
                throw std::runtime_error("Expected one --reimport-asset ID or --relink-source ID FILE.");
            }
            options.import_target = assets::parse_asset_id(tajs::editor::utf8(argv[++index]));
            options.relink_source = relink;
            if (relink) {
                std::wstring_view const path(argv[++index]);
                if (path.empty() || path.starts_with(L"--")) {
                    throw std::runtime_error("Relinking requires a source file.");
                }
                options.import_asset = path;
            }
        } else if (flag == L"--managed-source") {
            options.managed_source = true;
        } else if (flag == L"--allow-missing-textures") {
            options.allow_missing_textures = true;
        } else if (flag == L"--allow-index-matches") {
            options.allow_index_matches = true;
        } else if (flag == L"--replace-imported-hierarchy") {
            options.replace_imported_hierarchy = true;
        } else if (flag == L"--set-property" || flag == L"--reset-property") {
            bool const set = flag == L"--set-property";
            if (argc - index <= (set ? 3 : 2)) {
                throw std::runtime_error(set ? "--set-property expects ENTITY PROPERTY VALUE."
                                             : "--reset-property expects ENTITY PROPERTY.");
            }
            auto const entity = entity_id(argv[++index]);
            auto       property = tajs::editor::utf8(argv[++index]);
            auto       value = set ? std::optional(tajs::editor::utf8(argv[++index])) : std::nullopt;
            options.edits.push_back(
                tajs::scene::PropertyEdit{.entity = entity, .property = std::move(property), .value = std::move(value)});
        } else if (flag == L"--revert-composition" || flag == L"--detach-composition") {
            if (++index == argc) {
                throw std::runtime_error("Composition operations expect an entity ID.");
            }
            auto const operation =
                flag == L"--revert-composition" ? Options::CompositionEdit::Kind::Revert : Options::CompositionEdit::Kind::Detach;
            options.edits.push_back(Options::CompositionEdit{operation, entity_id(argv[index])});
        } else if (flag == L"--set-asset-property" || flag == L"--reset-asset-property") {
            bool const set = flag == L"--set-asset-property";
            if (argc - index <= (set ? 3 : 2)) {
                throw std::runtime_error("Expected ASSET_ID PROPERTY [VALUE].");
            }
            auto const id = assets::parse_asset_id(tajs::editor::utf8(argv[++index]));
            auto       property = tajs::editor::utf8(argv[++index]);
            auto       value = set ? std::optional(tajs::editor::utf8(argv[++index])) : std::nullopt;
            auto const operation = property == "geometry.weld_vertices" || property == "collision.bounds_padding_m"
                                       ? tajs::scene::AssetOperation::SetMeshBuildSetting
                                       : tajs::scene::AssetOperation::SetMaterialParameter;
            options.asset_edits.push_back(
                {.operation = operation, .asset = id, .property = std::move(property), .value = std::move(value)});
        } else if (flag == L"--set-material-texture" || flag == L"--clear-material-texture" || flag == L"--reset-material-texture") {
            bool const set = flag == L"--set-material-texture";
            if (argc - index <= (set ? 3 : 2)) {
                throw std::runtime_error(set ? "--set-material-texture expects MATERIAL_ID PROPERTY TEXTURE_ID."
                                             : "--clear-material-texture and --reset-material-texture expect MATERIAL_ID PROPERTY.");
            }
            auto const                                 id = assets::parse_asset_id(tajs::editor::utf8(argv[++index]));
            auto                                       property = tajs::editor::utf8(argv[++index]);
            std::optional<assets::AssetTextureBinding> binding;
            if (set || flag == L"--clear-material-texture") {
                binding.emplace();
            }
            if (set) {
                binding->texture = assets::parse_asset_id(tajs::editor::utf8(argv[++index]));
                if (!binding->texture) {
                    throw std::invalid_argument("Select a nonzero Texture 2D asset ID; use --clear-material-texture to clear a binding.");
                }
            }
            options.asset_edits.push_back({.operation = tajs::scene::AssetOperation::SetMaterialTexture,
                                           .asset = id,
                                           .property = std::move(property),
                                           .texture = binding});
        } else if (flag == L"--set-render-setting" || flag == L"--reset-render-setting" || flag == L"--set-diagnostics-setting" ||
                   flag == L"--reset-diagnostics-setting") {
            bool const set = flag == L"--set-render-setting" || flag == L"--set-diagnostics-setting";
            bool const diagnostic = flag == L"--set-diagnostics-setting" || flag == L"--reset-diagnostics-setting";
            if (argc - index <= (set ? 2 : 1)) {
                throw std::runtime_error("Expected render setting KEY [VALUE].");
            }
            auto property = tajs::editor::utf8(argv[++index]);
            auto value = set ? std::optional(tajs::editor::utf8(argv[++index])) : std::nullopt;
            options.render_edits.push_back({.property = std::move(property), .value = std::move(value), .diagnostics = diagnostic});
        } else if (flag == L"--place-asset") {
            if (++index == argc) {
                throw std::runtime_error("Expected an asset ID after --place-asset.");
            }
            options.place_asset = assets::parse_asset_id(tajs::editor::utf8(argv[index]));
        } else if (flag == L"--find-references") {
            if (++index == argc) {
                throw std::runtime_error("Expected an asset ID after --find-references.");
            }
            options.find_references = assets::parse_asset_id(tajs::editor::utf8(argv[index]));
        } else if (flag == L"--list-assets") {
            options.list_assets = true;
        } else if (flag == L"--list-properties") {
            options.list_properties = true;
        } else if (flag == L"--list-entities") {
            options.list_entities = true;
        } else if (flag == L"--list-render-settings") {
            options.list_render_settings = true;
        } else if (flag == L"--list-setting-schema") {
            options.list_setting_schema = true;
        } else if (flag == L"--graphics-info") {
            options.graphics_info = true;
        } else if (flag == L"--all-levels") {
            capture.all_levels = true;
        } else if (flag == L"--warp") {
            capture.warp = true;
        } else if (flag == L"--validate") {
            capture.validation = true;
        } else if (flag == L"--no-ao") {
            capture.ambient_occlusion = false;
        } else if (flag == L"--no-gpu-culling") {
            capture.gpu_frustum_culling = false;
        } else if (flag == L"--reflections") {
            capture.screen_reflections = true;
        } else if (flag == L"--linear") {
            capture.linear_capture = true;
        } else if (flag == L"--path-samples" || flag == L"--path-bounces" || flag == L"--size" || flag == L"--output" ||
                   flag == L"--technique") {
            if (++index == argc) {
                throw std::runtime_error("Expected a value after a capture option.");
            }
            std::wstring_view const value(argv[index]);
            if (flag == L"--path-samples") {
                capture.path_samples = positive_number(value, tajs::scene::RenderSettings::max_reference_samples, "Path sample count");
            } else if (flag == L"--path-bounces") {
                capture.path_bounces = positive_number(value, tajs::scene::RenderSettings::max_reference_bounces, "Path bounce count");
            } else if (flag == L"--size") {
                auto const separator = value.find(L'x');
                if (separator == std::wstring_view::npos) {
                    throw std::runtime_error("Capture size must use WIDTHxHEIGHT.");
                }
                constexpr unsigned limit{D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION};
                capture.width = positive_number(value.substr(0, separator), limit, "Width");
                capture.height = positive_number(value.substr(separator + 1), limit, "Height");
            } else if (flag == L"--output") {
                auto const output = std::ranges::find_if(outputs, [&](auto const& item) { return value == item.file_stem; });
                if (output == outputs.end() || output->stage == Stage::Reference) {
                    throw std::runtime_error("Unknown raster output. Use --path-samples for the path reference.");
                }
                capture.output = static_cast<Output>(output - outputs.begin());
            } else {
                auto const technique = std::ranges::find_if(techniques, [&](auto const& item) { return value == item.file_stem; });
                if (technique == techniques.end()) {
                    throw std::runtime_error("Expected hard, filtered, soft, or ray after --technique.");
                }
                capture.technique = static_cast<Technique>(technique - techniques.begin());
            }
        } else if (flag == L"--timings") {
            capture.timings = true;
        } else if (flag == L"--help") {
            options.help = true;
        } else {
            throw std::runtime_error("Unknown argument. Run TajsEngine --help.");
        }
    }
    return options;
}

std::filesystem::path assets_directory() {
    std::wstring executable(32'768, L'\0');
    DWORD const  length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) {
        throw std::runtime_error("Could not locate the viewer assets.");
    }
    executable.resize(length);
    return std::filesystem::path(executable).parent_path() / L"assets";
}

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

void write_diagnostics_settings_list(std::filesystem::path const& source) {
    namespace scene = tajs::scene;
    auto const descriptor = scene::is_native_project(source) ? std::optional(source) : scene::find_native_project(source);
    if (!descriptor)
        throw std::runtime_error("List diagnostics settings with --open FILE in a native project.");
    scene::NativeProject const project(*descriptor);
    auto const&                settings = project.descriptor().render_settings.diagnostics;
    std::cout << "setting\tvalue\tdefault\tmodified\trestart_required\n" << std::boolalpha;
    for (auto const& definition : scene::diagnostics_setting_schema()) {
        auto const value = definition.get(settings);
        std::cout << definition.key << '\t' << core::format_setting_value(value) << '\t'
                  << core::format_setting_value(definition.default_value) << '\t' << (value != definition.default_value) << '\t'
                  << definition.restart_required << '\n';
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
    auto                           project = std::make_unique<scene::NativeProject>(*descriptor);
    auto                           opened = project->read_level(scene::is_native_project(input) ? project->startup_level() : input);
    auto const                     references = scene::graph_asset_references(opened.level.document);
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
        write_asset_row(metadata.id, assets::asset_kind_name(metadata.kind), metadata.name, metadata.revision, metadata.dependencies);
    }
}

struct DiagnosticsSessionLifetime {
    DiagnosticsSessionLifetime() = default;
    DiagnosticsSessionLifetime(DiagnosticsSessionLifetime const&) = delete;
    DiagnosticsSessionLifetime& operator=(DiagnosticsSessionLifetime const&) = delete;
    DiagnosticsSessionLifetime(DiagnosticsSessionLifetime&&) = delete;
    DiagnosticsSessionLifetime& operator=(DiagnosticsSessionLifetime&&) = delete;

    bool started = false;
    void finish() {
        if (!started)
            return;
        tajs::diagnostics::sessions().stop();
        tajs::diagnostics::sessions().wait();
        started = false;
        auto const progress = tajs::diagnostics::sessions().progress();
        if (progress.state == tajs::diagnostics::SessionState::Failed)
            throw std::runtime_error("Diagnostics export: " + progress.error);
    }
    ~DiagnosticsSessionLifetime() {
        try {
            finish();
        } catch (...) {
        }
    }
};

tajs::scene::ProjectRenderSettings startup_diagnostics_policy(Options const& options) {
    TAJS_PROFILE_SCOPE_CATEGORY("Project diagnostics bootstrap", tajs::diagnostics::Category::Startup);
    auto source = options.capture.input;
    if (source.empty())
        source = options.native_project;
    std::optional<std::filesystem::path> project;
    if (tajs::scene::is_native_project(source))
        project = source;
    else if (tajs::scene::is_native_level(source))
        project = tajs::scene::find_native_project(source);
    auto settings = project ? tajs::scene::NativeProject(*project).descriptor().render_settings : tajs::scene::ProjectRenderSettings{};
    tajs::editor::apply_diagnostics_policy(settings.diagnostics);
    return settings;
}

tajs::diagnostics::CaptureManifest diagnostics_session_manifest(Options const& options, tajs::scene::ProjectRenderSettings const& settings,
                                                                std::filesystem::path const& shaders) {
    using namespace tajs;
    diagnostics::CaptureManifest manifest;
    manifest.session_name = options.capture.capture_directory.empty() ? "Editor startup" : "Offscreen capture";
    auto text = [](std::filesystem::path const& path) { return editor::utf8(path.wstring()); };
    auto source = options.capture.input;
    if (!source.empty())
        source = std::filesystem::absolute(source).lexically_normal();
    manifest.workload["scene"] = source.empty() ? "unsaved" : text(source);
    manifest.workload["cache_state"] = "unknown";
    manifest.workload["phase"] = options.capture.capture_directory.empty() ? "interactive_startup" : "offscreen_capture";
    for (auto const& [key, value] : options.diagnostics_context) {
        manifest.workload[key] = value;
        manifest.instrumentation["declared_context." + key] = "explicit command line declaration";
    }
    manifest.metadata["project_render_settings_at_launch"] = scene::encode_render_settings(settings.values);
    manifest.metadata["shader_directory"] = text(shaders);
    std::wstring executable(32768, L'\0');
    auto const   length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length != 0 && length < executable.size()) {
        executable.resize(length);
        manifest.metadata["executable_path"] = editor::utf8(executable);
    }
    auto const project = scene::is_native_project(source) ? std::optional(source)
                         : scene::is_native_level(source) ? scene::find_native_project(source)
                                                          : std::nullopt;
    if (project)
        manifest.metadata["project_directory"] = text(project->parent_path());
    manifest.instrumentation["diagnostics_settings"] = scene::encode_diagnostics_settings(settings.diagnostics);
    manifest.instrumentation["validation_cli"] = options.capture.validation ? "gpu" : "default";
    manifest.instrumentation["display_observations"] = "not_recorded";
    manifest.metadata["capture_width"] = std::to_string(options.capture.width);
    manifest.metadata["capture_height"] = std::to_string(options.capture.height);
    manifest.metadata["capture_path_samples"] = std::to_string(options.capture.path_samples);
    manifest.metadata["capture_path_bounces"] = options.capture.path_bounces ? std::to_string(*options.capture.path_bounces) : "project";
    manifest.metadata["capture_ao"] = options.capture.ambient_occlusion ? "project" : "disabled";
    manifest.metadata["capture_frustum_culling"] = options.capture.gpu_frustum_culling ? "project" : "disabled";
    manifest.metadata["capture_reflections"] = options.capture.screen_reflections ? "enabled" : "project";
    manifest.metadata["capture_output"] = options.capture.output         ? std::to_string(static_cast<unsigned>(*options.capture.output))
                                          : options.capture.path_samples ? "path_reference"
                                                                         : "all_non_reference";
    manifest.metadata["capture_technique"] =
        options.capture.technique ? std::to_string(static_cast<unsigned>(*options.capture.technique)) : "all";
    if (!options.capture.report_path.empty())
        manifest.artifacts.push_back(text(std::filesystem::absolute(options.capture.report_path)));
#if defined(TAJS_SOURCE_REVISION)
    manifest.metadata["source_revision"] = TAJS_SOURCE_REVISION;
#endif
#if defined(TAJS_SOURCE_DIRTY)
    manifest.metadata["source_dirty"] = TAJS_SOURCE_DIRTY;
#endif
#if defined(TAJS_BUILD_CONFIGURATION)
    manifest.metadata["build_configuration"] = TAJS_BUILD_CONFIGURATION;
#endif
    return manifest;
}

void begin_diagnostics_session(Options const& options, tajs::scene::ProjectRenderSettings const& settings,
                               std::filesystem::path const& shaders, DiagnosticsSessionLifetime& lifetime) {
    if (options.diagnostics_session.empty())
        return;
    using namespace tajs;
    diagnostics::SessionRequest request{
        .directory = std::filesystem::absolute(options.diagnostics_session),
        .manifest = diagnostics_session_manifest(options, settings, shaders),
        .duration_ms = options.diagnostics_duration_ms,
        .include_pre_trigger = true,
        .enrich_manifest = platform::diagnostics::enrich_manifest,
        .finalize_manifest = [](diagnostics::CaptureManifest& manifest, diagnostics::CaptureWindow const& window) {
            editor::finalize_render_manifest(manifest, window);
        }};
    std::string error;
    if (!diagnostics::sessions().start(std::move(request), &error))
        throw std::runtime_error("Diagnostics session: " + error);
    lifetime.started = true;
}

std::optional<int> run_diagnostics_command(Options const& options, int argc) {
    if (options.diagnostics_info) {
        if (argc != 2)
            throw std::runtime_error("--diagnostics-info is standalone and does not create a graphics device.");
        auto const                clock = tajs::diagnostics::clock_provider();
        tajs::document_json::Json info{
            {"schema_version", 1},
            {"kind", "diagnostics_backend_info"},
            {"native_recorder", {{"status", "available"}}},
            {"clock", {{"name", clock.name}, {"domain", clock.domain}, {"frequency_hz", clock.frequency}}},
            {"tracy", {{"compiled", tajs::diagnostics::tracy_compiled()}, {"connected", tajs::diagnostics::tracy_connected()}}},
            {"pix_markers", {{"compiled", tajs::graphics::pix_markers_compiled()}, {"effective_status", "unqueried"}}},
            {"adlx", {{"compiled", tajs::graphics::AdlxTelemetry::compiled()}, {"effective_status", "unqueried"}}},
            {"gpa", {{"compiled", tajs::graphics::GpuCounters::compiled()}, {"effective_status", "unqueried"}}},
            {"graphics_device", {{"created", false}, {"capability_status", "unqueried"}}},
            {"display_observations", {{"status", "not_recorded"}, {"provider", "external PresentMon workflow"}}}};
        std::cout << info.dump(2) << '\n';
        return 0;
    }
    if (!options.diagnostics_ags_library.empty()) {
        if (argc != 3 || !options.diagnostics_ags_library.is_absolute())
            throw std::runtime_error("Use --diagnostics-ags-info ABSOLUTE_DLL_PATH as a standalone explicit query.");
        auto const info = tajs::graphics::query_ags_info(options.diagnostics_ags_library);
        std::cout << tajs::graphics::vendor_status_name(info.status) << ": " << info.reason << '\n'
                  << "Driver: " << info.driver_version << "\nSoftware: " << info.software_version << '\n';
        for (auto const& device : info.devices) {
            std::cout << std::format("{} vendor=0x{:04x} device=0x{:04x} compute_units={} work_groups={} local_bytes={}\n", device.name,
                                     device.vendor_id, device.device_id, device.compute_units, device.work_groups, device.local_bytes);
        }
        std::cout << "AGS enumeration is not silently matched to the rendering adapter.\n";
        return info.status == tajs::graphics::VendorStatus::Error ? 1 : 0;
    }
    if (options.diagnostics_compare) {
        if (argc != 4)
            throw std::runtime_error("--diagnostics-compare requires only two saved session paths.");
        auto const comparison = tajs::diagnostics::compare_sessions(tajs::diagnostics::read_session(options.diagnostics_compare->first),
                                                                    tajs::diagnostics::read_session(options.diagnostics_compare->second));
        std::cout << tajs::diagnostics::comparison_json(comparison) << '\n';
        return comparison.comparable ? 0 : 2;
    }
    if ((options.diagnostics_duration_ms != 0 || !options.diagnostics_context.empty()) && options.diagnostics_session.empty()) {
        throw std::runtime_error("Diagnostics duration/context require --diagnostics-session DIRECTORY.");
    }
    if (options.list_diagnostics_settings) {
        if (argc != 4 || options.capture.input.empty())
            throw std::runtime_error("--list-diagnostics-settings requires only --open FILE.tproject or FILE.tlevel.");
        write_diagnostics_settings_list(options.capture.input);
        return 0;
    }
    return std::nullopt;
}

} // namespace

int wmain(int const argc, wchar_t** argv) {
    bool interactive = false;
    bool scripted = false;
    bool logging_attempted = false;
    bool runtime_started = false;
    static_cast<void>(tajs::platform::diagnostics::install_native_clock());
    tajs::diagnostics::name_thread("Editor main");
    DiagnosticsSessionLifetime diagnostics_session;
    try {
        auto const options = [&] {
            TAJS_PROFILE_SCOPE_CATEGORY("Parse startup options", tajs::diagnostics::Category::Startup);
            return parse_options(argc, argv);
        }();
        auto const& capture = options.capture;
        if (options.help) {
            std::cout
                << "TajsEngine [--open FILE] [--capture-dir DIRECTORY] [--capture-report FILE] [--all-levels] [--warp] [--validate] [--no-ao] [--no-gpu-culling] [--reflections] [--timings] [--linear] [--path-samples COUNT [--path-bounces COUNT]] [--size WIDTHxHEIGHT] [--technique NAME] [--output NAME]\n";
            std::cout
                << "TajsEngine --open FILE --set-property ENTITY PROPERTY VALUE [--reset-property ENTITY PROPERTY] --save-level FILE\n";
            std::cout << "TajsEngine --list-properties\n";
            std::cout << "TajsEngine --open FILE.tproject --list-entities\n";
            std::cout << "TajsEngine --open FILE.tlevel --revert-composition ENTITY --save-level FILE.tlevel\n";
            std::cout << "TajsEngine --open FILE.tlevel --detach-composition ENTITY --save-level FILE.tlevel\n";
            std::cout << "TajsEngine --open FILE.tproject --list-render-settings\n";
            std::cout << "TajsEngine --list-setting-schema\n";
            std::cout << "TajsEngine --graphics-info [--warp] [--validate]\n";
            std::cout << "TajsEngine --diagnostics-info | --diagnostics-ags-info ABSOLUTE_DLL_PATH\n";
            std::cout << "TajsEngine --diagnostics-compare SESSION_A SESSION_B\n";
            std::cout
                << "TajsEngine --open FILE --diagnostics-session NEW_DIRECTORY [--diagnostics-duration-ms MS] [--diagnostics-context cache_state=warm]\n";
            std::cout << "TajsEngine --open FILE.tproject --list-diagnostics-settings\n";
            std::cout << "TajsEngine --project FILE.tproject --set-diagnostics-setting KEY VALUE [--reset-diagnostics-setting KEY]\n";
            std::cout << "TajsEngine --project FILE.tproject --init-project NAME [--content-root DIRECTORY]... [--levels-root DIRECTORY]\n";
            std::cout
                << "TajsEngine --project FILE.tproject [--list-assets] [--import-asset FILE] [--set-asset-property ID PROPERTY VALUE]\n";
            std::cout
                << "TajsEngine --project FILE.tproject --import-asset FILE [--import-destination PROJECT_RELATIVE_FOLDER] [--managed-source] [--allow-missing-textures]\n";
            std::cout
                << "TajsEngine --project FILE.tproject --reimport-asset ASSET_ID [--replace-imported-hierarchy] [--allow-index-matches] [--allow-missing-textures]\n";
            std::cout
                << "TajsEngine --project FILE.tproject --relink-source ASSET_ID FILE [--managed-source] [--replace-imported-hierarchy] [--allow-index-matches] [--allow-missing-textures]\n";
            std::cout << "TajsEngine --project FILE.tproject --set-material-texture MATERIAL_ID PROPERTY TEXTURE_ID\n";
            std::cout << "TajsEngine --project FILE.tproject --clear-material-texture MATERIAL_ID PROPERTY\n";
            std::cout << "TajsEngine --project FILE.tproject --reset-material-texture MATERIAL_ID PROPERTY\n";
            std::cout << "TajsEngine --project FILE.tproject --find-references ASSET_ID\n";
            std::cout << "TajsEngine --project FILE.tproject --set-render-setting KEY VALUE [--reset-render-setting KEY]\n";
            std::cout << "TajsEngine --project FILE.tproject --place-asset ID [--open FILE.tlevel] --save-level FILE.tlevel\n";
            std::cout << "TajsEngine --ui-script FILE [--open FILE] [--warp] [--validate]\n";
            std::cout
                << "Open a .tproject or .tlevel. Import glTF, GLB, OBJ, or FBX as project assets. Save levels inside Content/Levels.\n";
            return 0;
        }
        if (auto const result = run_diagnostics_command(options, argc)) {
            return *result;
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
        open_application_log(capture.validation);
        logging_attempted = true;
        if (options.graphics_info) {
            for (int index = 1; index < argc; ++index) {
                std::wstring_view const flag(argv[index]);
                if (flag != L"--graphics-info" && flag != L"--warp" && flag != L"--validate") {
                    throw std::invalid_argument("--graphics-info accepts only --warp and --validate.");
                }
            }
            tajs::graphics::Device device(capture.warp, capture.validation);
            auto const&            caps = device.capabilities();
            std::cout << std::format("Agility SDK {}\nShader Model {}.{} (renderer target 6.8)\nResource binding tier {}\n"
                                     "Wave operations: {} ({}-{} lanes)\nNative 16-bit arithmetic: {}\n"
                                     "Enhanced barriers: {}\nDXR tier: {}\nMesh shader tier: {}\n",
                                     TAJS_D3D12_SDK_VERSION, static_cast<unsigned>(caps.shader_model) >> 4U,
                                     static_cast<unsigned>(caps.shader_model) & 15U, static_cast<unsigned>(caps.resource_binding),
                                     caps.wave_operations, caps.wave_lane_minimum, caps.wave_lane_maximum, caps.native_16bit_operations,
                                     caps.enhanced_barriers, static_cast<unsigned>(caps.raytracing),
                                     static_cast<unsigned>(caps.mesh_shaders));
            std::cout << std::format("Direct descriptor-heap indexing: {}\nGPU descriptor copies (Tier 4): {}\n"
                                     "Pixel barycentrics: {}\n64-bit atomics: {}\nTyped RGBA16 UAV loads: {}\n"
                                     "Variable-rate shading tier: {}\nConservative rasterization tier: {}\n"
                                     "Tiled resources tier: {}\nSampler feedback tier: {}\n",
                                     caps.direct_heap_indexing, caps.gpu_descriptor_copy, caps.barycentrics, caps.int64_atomics,
                                     caps.typed_uav_rgba16, static_cast<unsigned>(caps.variable_shading_rate),
                                     static_cast<unsigned>(caps.conservative_rasterization), static_cast<unsigned>(caps.tiled_resources),
                                     static_cast<unsigned>(caps.sampler_feedback));
            return 0;
        }
        assets::initialize_derived_data_preferences();
        bool const has_capture_options = capture.all_levels || !capture.report_path.empty() || capture.linear_capture ||
                                         capture.path_samples != 0 || capture.path_bounces || capture.technique || capture.output ||
                                         capture.width != 1280 || capture.height != 720;
        bool const rendering = has_capture_options || !capture.capture_directory.empty() || !capture.gpu_frustum_culling ||
                               !capture.ambient_occlusion || capture.screen_reflections || capture.timings || capture.warp ||
                               capture.validation;
        scripted = !options.ui_script.empty();
        bool const importing = !options.import_asset.empty() || options.import_target.has_value();
        if ((!importing && (options.managed_source || options.allow_index_matches || options.allow_missing_textures ||
                            options.replace_imported_hierarchy)) ||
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
        if (options.initialize_project) {
            if (options.native_project.empty() || importing || options.place_asset || options.list_assets || options.find_references ||
                !options.asset_edits.empty() || !options.edits.empty() || !options.render_edits.empty() || !capture.input.empty() ||
                !capture.capture_directory.empty() || !options.save_level.empty() || scripted || has_capture_options) {
                throw std::runtime_error("Use --project FILE.tproject --init-project NAME on its own.");
            }
            tajs::scene::ProjectContentLayout layout;
            if (!options.content_roots.empty()) {
                layout.content_roots = options.content_roots;
            }
            layout.levels_root = options.levels_root;
            tajs::scene::create_native_project(options.native_project, *options.initialize_project, std::move(layout));
            return 0;
        }
        if (!options.native_project.empty() && !options.render_edits.empty()) {
            if (options.list_assets || options.find_references || options.place_asset || !options.asset_edits.empty() || importing ||
                !options.edits.empty() || !capture.input.empty() || !options.save_level.empty() || scripted || rendering) {
                throw std::runtime_error("Edit project render settings with --project FILE.tproject and render setting edits.");
            }
            apply_project_render_edits(options);
            return 0;
        }
        if (!options.render_edits.empty()) {
            throw std::runtime_error("Render setting edits require --project FILE.tproject.");
        }
        if (options.list_assets || options.find_references || importing || options.place_asset || !options.asset_edits.empty() ||
            !options.native_project.empty()) {
            if (options.native_project.empty() || scripted || has_capture_options || !capture.capture_directory.empty() ||
                !options.edits.empty() || (!options.place_asset && (!options.save_level.empty() || !capture.input.empty())) ||
                (!options.list_assets && !options.find_references && !importing && !options.place_asset && options.asset_edits.empty())) {
                throw std::runtime_error("Use --project FILE.tproject with asset import, listing, edits, placement, or reference lookup.");
            }
            author_native_assets(options);
            return 0;
        }
        if (scripted &&
            (!capture.capture_directory.empty() || has_capture_options || !options.edits.empty() || !options.save_level.empty())) {
            throw std::runtime_error("--ui-script runs the editor and requires an interactive session.");
        }
        if (!options.edits.empty() || !options.save_level.empty()) {
            if (rendering) {
                throw std::runtime_error("Property edits must be used without rendering or viewport options.");
            }
            apply_edits(options);
            return 0;
        }
        if (capture.capture_directory.empty() && !capture.gpu_frustum_culling) {
            throw std::runtime_error("--no-gpu-culling is for offscreen captures. Use Project settings in the editor.");
        }
        if (capture.capture_directory.empty() && capture.screen_reflections) {
            throw std::runtime_error("--reflections is for offscreen captures. Use Project settings in the editor.");
        }
        if (capture.path_samples != 0 && (capture.technique || capture.output)) {
            throw std::runtime_error("--path-samples selects its own reference technique and output.");
        }
        if (capture.path_bounces && capture.path_samples == 0U) {
            throw std::runtime_error("--path-bounces requires --path-samples.");
        }
        if (capture.capture_directory.empty() && has_capture_options) {
            throw std::runtime_error("Capture options require --capture-dir.");
        }
        auto const assets = assets_directory();
        auto const diagnostic_settings = startup_diagnostics_policy(options);
        begin_diagnostics_session(options, diagnostic_settings, assets, diagnostics_session);
        runtime_started = true;
        interactive = capture.capture_directory.empty();
        if (interactive) {
            core::enable_log_history();
        }
        core::log(core::LogLevel::Info, "host", interactive ? "Starting native editor" : "Starting offscreen capture");
        core::log_path(core::LogLevel::Debug, "host", "Runtime asset directory", assets);
        if (interactive) {
            DWORD console_processes[2]{};
            if (GetConsoleProcessList(console_processes, 2) == 1) {
                ShowWindow(GetConsoleWindow(), SW_HIDE);
            }
            tajs::editor::run(assets, capture.input, capture.warp, capture.validation, capture.ambient_occlusion, options.ui_script);
        } else {
            auto const report = tajs::capture::capture_batch(capture, assets, &std::wcout);
            if (!capture.report_path.empty()) {
                tajs::platform::write_atomic_file(capture.report_path,
                                                  [&](std::ostream& out) { tajs::capture::write_capture_report(out, report); });
            }
            core::log_path(core::LogLevel::Info, "host", "Capture batch finished", capture.capture_directory);
        }
        core::log(core::LogLevel::Info, "host", "Session finished");
        diagnostics_session.finish();
        return 0;
    } catch (std::exception const& error) {
        if (!logging_attempted) {
            open_application_log(false);
        }
        core::log(core::LogLevel::Error, "host", error.what());
        if (runtime_started && tajs::diagnostics::recorder().enabled()) {
            try {
                auto const failure = tajs::editor::editor_preferences_path().parent_path() / L"failures" /
                                     std::format(L"failure-{}-{}", GetCurrentProcessId(), tajs::diagnostics::next_id());
                static_cast<void>(tajs::platform::diagnostics::write_failure_bundle(failure, error.what()));
            } catch (...) {
            }
        }
        std::cerr << "TajsEngine: " << error.what() << '\n';
        if (interactive && !scripted) {
            MessageBoxA(nullptr, error.what(), "TajsEngine", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}
