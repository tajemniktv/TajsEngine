#include <iostream>

#include "editor/editor.h"
#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "engine/assets/native_import.h"
#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"
#include "engine/scene/authoring.h"
#include "engine/scene/components.h"
#include "engine/scene/material_properties.h"
#include "tools/capture/capture.h"

#include <charconv>
#include <chrono>
#include <stdexcept>
#include <format>
#include <string_view>
#include <cwchar>
#include <cwctype>
#include <optional>
#include <algorithm>

namespace {
namespace core = tajs::core;
namespace assets = tajs::assets;
using namespace tajs::renderer;

void open_application_log(bool validation) noexcept {
    try {
        const auto time = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
        const auto name = std::format(L"TajsEngine-{:%Y%m%dT%H%M%S}Z-{}.log", time, GetCurrentProcessId());
        const auto destination = tajs::editor::editor_preferences_path().parent_path() / L"logs" / name;
        core::open_log(destination, validation ? core::LogLevel::Debug : core::LogLevel::Info);
    } catch (...) {
        // The editor and command line remain usable without a writable log.
    }
}

struct Options {
    tajs::capture::CaptureOptions capture;
    std::vector<tajs::scene::PropertyEdit> edits;
    std::filesystem::path save_scene;
    std::filesystem::path ui_script;
    bool help = false;
    bool list_properties = false;
    std::filesystem::path asset_database, import_asset;
    std::optional<assets::AssetId> place_asset;
    struct AssetPropertyEdit {
        assets::AssetId id;
        std::string property;
        std::optional<std::string> value;
    };
    std::vector<AssetPropertyEdit> asset_edits;
    bool list_assets = false;
};

template<class Number>
Number parse_ascii_number(std::wstring_view value, const char *error) {
    if (value.starts_with(L'+')) {
        value.remove_prefix(1);
    }
    if (value.empty() || value.find_first_not_of(L"0123456789.-+eE") != std::wstring_view::npos) {
        throw std::runtime_error(error);
    }
    std::string text;
    text.reserve(value.size());
    for (const wchar_t character : value) {
        text.push_back(static_cast<char>(character));
    }
    Number number{};
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end) {
        throw std::runtime_error(error);
    }
    return number;
}

unsigned positive_number(std::wstring_view value, unsigned maximum, const char *name) {
    if (value.empty() || value.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
        throw std::runtime_error(std::format("{} must be a positive integer.", name));
    }
    const std::wstring number(value);
    const auto result = std::wcstoul(number.c_str(), nullptr, 10);
    if (result == 0 || result > maximum) {
        throw std::runtime_error(std::format("{} must be between 1 and {}.", name, maximum));
    }
    return static_cast<unsigned>(result);
}

tajs::scene::EntityId entity_id(std::wstring_view value) {
    const auto id = parse_ascii_number<tajs::scene::EntityId>(value, "Entity ID must be a nonzero decimal integer.");
    if (id == 0) {
        throw std::runtime_error("Entity ID must be a nonzero decimal integer.");
    }
    return id;
}

Options parse_options(int argc, wchar_t **argv) {
    Options options;
    auto &capture = options.capture;
    bool legacy_roughness = false;
    for (int index = 1; index < argc; ++index) {
        const std::wstring_view flag(argv[index]);
        if (flag == L"--scene" || flag == L"--capture-dir" || flag == L"--capture-report" ||
            flag == L"--save-scene" || flag == L"--ui-script" || flag == L"--asset-db" || flag == L"--import-asset") {
            if (++index == argc || std::wstring_view(argv[index]).starts_with(L"--") || !argv[index][0]) {
                throw std::runtime_error("Expected a path after a file or directory option.");
            }
            if (flag == L"--scene") {
                capture.scene = argv[index];
            } else if (flag == L"--capture-dir") {
                capture.capture_directory = argv[index];
            } else if (flag == L"--capture-report") {
                capture.report_path = argv[index];
            } else if (flag == L"--ui-script") {
                options.ui_script = argv[index];
            } else if (flag == L"--asset-db") {
                options.asset_database = argv[index];
            } else if (flag == L"--import-asset") {
                options.import_asset = argv[index];
            } else {
                options.save_scene = argv[index];
            }
        } else if (flag == L"--set-roughness") {
            if (index + 2 >= argc || legacy_roughness) {
                throw std::runtime_error("--set-roughness requires one entity ID and one roughness.");
            }
            const auto entity = entity_id(argv[++index]);
            const auto value = std::wstring_view(argv[++index]);
            static_cast<void>(parse_ascii_number<float>(value, "Roughness must be a number between 0 and 1."));
            options.edits.push_back({entity, "material.roughness", tajs::editor::utf8(value)});
            legacy_roughness = true;
        } else if (flag == L"--set-property" || flag == L"--reset-property") {
            const bool set = flag == L"--set-property";
            if (argc - index <= (set ? 3 : 2)) {
                throw std::runtime_error(set ? "--set-property expects ENTITY PROPERTY VALUE."
                                             : "--reset-property expects ENTITY PROPERTY.");
            }
            const auto entity = entity_id(argv[++index]);
            auto property = tajs::editor::utf8(argv[++index]);
            auto value = set ? std::optional(tajs::editor::utf8(argv[++index])) : std::nullopt;
            options.edits.push_back({entity, std::move(property), std::move(value)});
        } else if (flag == L"--set-asset-property" || flag == L"--reset-asset-property") {
            const bool set = flag == L"--set-asset-property";
            if (argc - index <= (set ? 3 : 2)) throw std::runtime_error("Expected ASSET_ID PROPERTY [VALUE].");
            const auto id = assets::parse_asset_id(tajs::editor::utf8(argv[++index]));
            auto property = tajs::editor::utf8(argv[++index]);
            auto value = set ? std::optional(tajs::editor::utf8(argv[++index])) : std::nullopt;
            options.asset_edits.push_back({id, std::move(property), std::move(value)});
        } else if (flag == L"--place-asset") {
            if (++index == argc) throw std::runtime_error("Expected an asset ID after --place-asset.");
            options.place_asset = assets::parse_asset_id(tajs::editor::utf8(argv[index]));
        } else if (flag == L"--list-assets") {
            options.list_assets = true;
        } else if (flag == L"--list-properties") {
            options.list_properties = true;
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
        } else if (flag == L"--path-samples" || flag == L"--size" ||
                   flag == L"--output" || flag == L"--technique") {
            if (++index == argc) {
                throw std::runtime_error("Expected a value after a capture option.");
            }
            const std::wstring_view value(argv[index]);
            if (flag == L"--path-samples") {
                capture.path_samples = positive_number(value, tajs::scene::RenderSettings::max_reference_samples,
                                                       "Path sample count");
            } else if (flag == L"--size") {
                const auto separator = value.find(L'x');
                if (separator == std::wstring_view::npos) {
                    throw std::runtime_error("Capture size must use WIDTHxHEIGHT.");
                }
                const auto limit = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
                capture.width = positive_number(value.substr(0, separator), limit, "Width");
                capture.height = positive_number(value.substr(separator + 1), limit, "Height");
            } else if (flag == L"--output") {
                const auto output = std::ranges::find_if(outputs, [&](const auto &item) { return value == item.file_stem; });
                if (output == outputs.end() || output->stage == Stage::Reference) {
                    throw std::runtime_error("Unknown raster output. Use --path-samples for the path reference.");
                }
                capture.output = static_cast<Output>(output - outputs.begin());
            } else {
                const auto technique = std::ranges::find_if(techniques, [&](const auto &item) { return value == item.file_stem; });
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
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) {
        throw std::runtime_error("Could not locate the viewer assets.");
    }
    executable.resize(length);
    return std::filesystem::path(executable).parent_path() / L"assets";
}

void write_property_list(std::ostream &out) {
    using namespace tajs::scene;
    constexpr std::array kinds{"number", "linear_rgb", "boolean", "path"};
    constexpr std::array units{"-", "m", "cd/m2"};
    out << "property\ttype\tunit\treset\nname\tstring\t-\tfalse\n";
    for (const auto property : local_position_properties) {
        out << property << "\tnumber\tm\tfalse\n";
    }
    for (const auto &material : material_properties) {
        out << "material." << material.name << '\t' << kinds[static_cast<unsigned>(material.kind)]
            << '\t' << units[static_cast<unsigned>(material.unit)] << "\ttrue\n";
    }
}

void apply_edits(const Options &options) {
    const auto &input = options.capture.scene;
    const auto &output = options.save_scene;
    if (input.empty() || output.empty() || options.edits.empty()) {
        throw std::runtime_error("Property authoring requires --scene, at least one property edit, and --save-scene.");
    }
    auto document = tajs::scene::read_scene(input);
    for (const auto &edit : options.edits) {
        try {
            tajs::scene::apply_property_edit(document, edit);
        } catch (const std::exception &error) {
            throw std::runtime_error(std::format("Entity {} property '{}': {}", edit.entity, edit.property, error.what()));
        }
    }
    tajs::scene::save_scene_file(output, document);
}

void author_assets(const Options &options) {
    using namespace tajs;
    if (options.asset_database.empty()) throw std::runtime_error("Asset authoring requires --asset-db FILE.");
    const auto path = std::filesystem::absolute(options.asset_database).lexically_normal();
    const bool changes_database = !options.import_asset.empty() || !options.asset_edits.empty();
    if (options.place_asset && changes_database) {
        throw std::runtime_error("Save asset imports or edits before running a placement command.");
    }
    assets::AssetDatabase database;
    if (std::filesystem::exists(path)) database = assets::load_asset_database(path);
    else if (options.import_asset.empty()) throw std::runtime_error("Asset database file does not exist.");

    assets::AssetId imported;
    if (!options.import_asset.empty()) {
        const auto &source = options.import_asset;
        if (scene::is_gltf(source)) {
            imported = assets::import_gltf_prefab(database, source, assets::load_gltf(source), true);
        } else {
            auto extension = source.extension().wstring();
            std::ranges::transform(extension, extension.begin(), [](wchar_t value) { return std::towlower(value); });
            const auto kind = extension == L".hdr" ? assets::AssetKind::EnvironmentTexture : assets::AssetKind::Texture2D;
            imported = assets::import_texture_asset(database, source, assets::read_texture_source(source, kind), true);
        }
    }
    for (const auto &edit : options.asset_edits) {
        database.set_material_parameter(edit.id, edit.property,
            edit.value ? std::optional<std::string_view>(*edit.value) : std::nullopt);
    }
    if (changes_database) assets::save_asset_database(path, database);
    if (imported) std::cout << "imported\t" << assets::asset_id_string(imported) << '\n';

    if (options.place_asset) {
        if (options.save_scene.empty()) throw std::runtime_error("Asset placement requires --save-scene FILE.");
        const auto *record = database.find(*options.place_asset);
        if (!record) throw std::runtime_error("Unknown asset ID.");
        auto document = options.capture.scene.empty() ? scene::SceneDocument{} : scene::read_scene(options.capture.scene);
        if (!document.asset_database.empty() && document.asset_database != path) {
            throw std::runtime_error("The destination scene references a different asset database.");
        }
        if (record->get<assets::StaticMeshAsset>()) scene::place_mesh(document, record->id, record->name);
        else if (const auto *prefab = record->get<assets::PrefabAsset>()) scene::instantiate_prefab(document, *prefab, database);
        else throw std::runtime_error("Only static meshes and prefabs can be placed.");
        document.asset_database = path;
        scene::resolve_scene_assets(document, database);
        scene::save_scene_file(options.save_scene, document);
    }

    if (options.list_assets) {
        std::cout << "id\tkind\tname\trevision\tdependencies\n";
        for (const auto &record : database.records()) {
            std::cout << assets::asset_id_string(record.id) << '\t' << assets::asset_kind_name(record.kind()) << '\t'
                      << record.name << '\t' << record.revision << '\t';
            std::string_view separator;
            for (const auto id : record.dependencies()) {
                std::cout << separator << assets::asset_id_string(id);
                separator = ",";
            }
            std::cout << '\n';
        }
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    bool interactive = false;
    bool scripted = false;
    bool logging_attempted = false;
    try {
        const auto options = parse_options(argc, argv);
        const auto &capture = options.capture;
        if (options.help) {
            std::cout << "TajsEngine [--scene FILE] [--capture-dir DIRECTORY] [--capture-report FILE] [--warp] [--validate] [--no-ao] [--no-gpu-culling] [--reflections] [--timings] [--linear] [--path-samples COUNT] [--size WIDTHxHEIGHT] [--technique NAME] [--output NAME]\n";
            std::cout << "TajsEngine --scene FILE --set-property ENTITY PROPERTY VALUE [--reset-property ENTITY PROPERTY] --save-scene FILE\n";
            std::cout << "TajsEngine --list-properties\n";
            std::cout << "TajsEngine --asset-db FILE [--list-assets] [--import-asset FILE] [--set-asset-property ID PROPERTY VALUE]\n";
            std::cout << "TajsEngine --asset-db FILE --place-asset ID [--scene FILE] --save-scene FILE\n";
            std::cout << "TajsEngine --ui-script FILE [--scene FILE] [--warp] [--validate]\n";
            std::cout << "FILE may be a .tajsproject, .scene, .gltf or .glb file. --save-scene writes a .scene file.\n";
            return 0;
        }
        if (options.list_properties) {
            if (argc != 2) {
                throw std::runtime_error("--list-properties is a standalone command.");
            }
            write_property_list(std::cout);
            return 0;
        }
        open_application_log(capture.validation);
        logging_attempted = true;
        const bool has_capture_options = !capture.report_path.empty() || capture.linear_capture || capture.path_samples != 0 ||
            capture.technique || capture.output || capture.width != 1280 || capture.height != 720;
        scripted = !options.ui_script.empty();
        if (!options.asset_database.empty() || options.list_assets || !options.import_asset.empty() ||
            options.place_asset || !options.asset_edits.empty()) {
            if (scripted || has_capture_options || !capture.capture_directory.empty() || !options.edits.empty() ||
                (!options.place_asset && (!options.save_scene.empty() || !capture.scene.empty())) ||
                (!options.list_assets && options.import_asset.empty() && !options.place_asset && options.asset_edits.empty())) {
                throw std::runtime_error("Use asset authoring with its own asset, import, placement, or listing options.");
            }
            author_assets(options);
            return 0;
        }
        if (scripted && (!capture.capture_directory.empty() || has_capture_options ||
                         !options.edits.empty() || !options.save_scene.empty())) {
            throw std::runtime_error("--ui-script runs the editor and requires an interactive session.");
        }
        if (!options.edits.empty() || !options.save_scene.empty()) {
            if (has_capture_options || !capture.capture_directory.empty() || !capture.gpu_frustum_culling ||
                !capture.ambient_occlusion || capture.screen_reflections || capture.timings || capture.warp || capture.validation) {
                throw std::runtime_error("Property edits must be used without rendering or viewport options.");
            }
            apply_edits(options);
            return 0;
        }
        if (capture.capture_directory.empty() && !capture.gpu_frustum_culling) {
            throw std::runtime_error("--no-gpu-culling is for offscreen captures. Use Scene settings in the editor.");
        }
        if (capture.capture_directory.empty() && capture.screen_reflections) {
            throw std::runtime_error("--reflections is for offscreen captures. Use Render settings in the editor.");
        }
        if (capture.path_samples != 0 && (capture.technique || capture.output)) {
            throw std::runtime_error("--path-samples selects its own reference technique and output.");
        }
        if (capture.capture_directory.empty() && has_capture_options) {
            throw std::runtime_error("Capture options require --capture-dir.");
        }
        const auto assets = assets_directory();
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
            tajs::editor::run(assets, capture.scene, capture.warp, capture.validation, capture.ambient_occlusion, options.ui_script);
        } else {
            const auto report = tajs::capture::capture_batch(capture, assets, &std::wcout);
            if (!capture.report_path.empty()) {
                tajs::platform::write_atomic_file(capture.report_path, [&](std::ostream &out) {
                    tajs::capture::write_capture_report(out, report);
                });
            }
            core::log_path(core::LogLevel::Info, "host", "Capture batch finished", capture.capture_directory);
        }
        core::log(core::LogLevel::Info, "host", "Session finished");
        return 0;
    } catch (const std::exception &error) {
        if (!logging_attempted) {
            open_application_log(false);
        }
        core::log(core::LogLevel::Error, "host", error.what());
        std::cerr << "TajsEngine: " << error.what() << '\n';
        if (interactive && !scripted) {
            MessageBoxA(nullptr, error.what(), "TajsEngine", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}
