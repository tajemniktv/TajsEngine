#include "application/options.h"

#include "editor/scene_tools.h"
#include "engine/assets/material_properties.h"
#include "tools/capture/experiment.h"

#include <algorithm>
#include <charconv>
#include <cwchar>
#include <cwctype>
#include <format>
#include <iostream>
#include <stdexcept>

namespace tajs::application {
using namespace tajs::renderer;

namespace {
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

ShadowReceiverRequest parse_shadow_receiver(std::wstring_view const value) {
    constexpr auto error = "Expected three zero-based unsigned integers X,Y,LIGHT after --shadow-receiver.";
    auto const     first = value.find(L',');
    auto const     last = value.rfind(L',');
    if (first == last || value.find_first_not_of(L"0123456789,") != std::wstring_view::npos) {
        throw std::runtime_error(error);
    }
    return {.x = parse_ascii_number<unsigned>(value.substr(0, first), error),
            .y = parse_ascii_number<unsigned>(value.substr(first + 1, last - first - 1), error),
            .light = parse_ascii_number<unsigned>(value.substr(last + 1), error)};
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
} // namespace

Options parse_options(int argc, wchar_t** argv) {
    Options options;
    auto&   capture = options.capture;
    bool    repeated_selector = false;
    using Mode = Options::ExperimentMode;
    int start = 1;
    if (argc > 1 && std::wstring_view(argv[1]) == L"--experiment") {
        options.experiment = Mode::Preserve;
        start = 2;
    } else if (argc > 1 && std::wstring_view(argv[1]) == L"--replay-experiment") {
        if (argc < 3 || !argv[2][0] || std::wstring_view(argv[2]).starts_with(L"--")) {
            throw std::invalid_argument("Provide the preserved experiment directory after --replay-experiment.");
        }
        options.experiment = Mode::Replay;
        capture.input = argv[2];
        start = 3;
    }
    std::vector<std::wstring_view> experiment_flags;
    for (int index = start; index < argc; ++index) {
        std::wstring_view const option(argv[index]);
        auto                    flag = option;
        if (options.experiment != Mode::None && flag != L"--output") {
            if (std::ranges::contains(experiment_flags, flag)) {
                throw std::invalid_argument("Specify each experiment option once. Only --output accepts multiple diagnostics.");
            }
            experiment_flags.push_back(flag);
        }
        if (options.experiment != Mode::None && flag != L"--capture-dir" && flag != L"--validate") {
            if (options.experiment == Mode::Replay) {
                throw std::invalid_argument("Replay uses the preserved definition. Only --capture-dir and --validate are accepted.");
            }
            if (flag != L"--open" && flag != L"--size" && flag != L"--technique" && flag != L"--primary-visibility" &&
                flag != L"--compare-primary-visibility" && flag != L"--compare-technique" && flag != L"--output" &&
                flag != L"--debug-light" && flag != L"--capture-camera") {
                throw std::invalid_argument("Unsupported experiment option. See TajsEngine --help.");
            }
        }
        if (option == L"--scene") {
            flag = L"--open";
        }
        if (parse_diagnostics_option(flag, index, argc, argv, options)) {
            continue;
        }
        if (flag == L"--open" || flag == L"--capture-dir" || flag == L"--capture-report" || flag == L"--camera-route" ||
            flag == L"--save-scene" || flag == L"--ui-script" || flag == L"--import-asset" || flag == L"--import-destination" ||
            flag == L"--project" || flag == L"--export-glb" || flag == L"--export-caustics") {
            if (++index == argc || std::wstring_view(argv[index]).starts_with(L"--") || !argv[index][0]) {
                throw std::runtime_error("Expected a path after a file or directory option.");
            }
            if (flag == L"--open") {
                capture.input = argv[index];
            } else if (flag == L"--export-glb") {
                options.export_glb = argv[index];
            } else if (flag == L"--export-caustics") {
                options.export_caustics = argv[index];
            } else if (flag == L"--capture-dir") {
                capture.capture_directory = argv[index];
            } else if (flag == L"--capture-report") {
                repeated_selector = repeated_selector || !capture.report_path.empty();
                capture.report_path = argv[index];
            } else if (flag == L"--camera-route") {
                capture.camera_route = argv[index];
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
                options.save_scene = argv[index];
            }
        } else if (flag == L"--capture-camera") {
            if (++index == argc || capture.camera_entity || capture.frame_bounds) {
                throw std::invalid_argument("Specify one camera entity ID or bounds after --capture-camera.");
            }
            if (std::wstring_view(argv[index]) == L"bounds")
                capture.frame_bounds = true;
            else
                capture.camera_entity = entity_id(argv[index]);
        } else if (flag == L"--init-project") {
            if (++index == argc) {
                throw std::runtime_error("--init-project requires a project name.");
            }
            options.initialize_project = tajs::editor::utf8(argv[index]);
        } else if (flag == L"--content-root") {
            if (++index == argc || std::wstring_view(argv[index]).starts_with(L"--") || !argv[index][0]) {
                throw std::runtime_error("Expected a relative directory after the project layout option.");
            }
            options.content_roots.emplace_back(argv[index]);
        } else if (flag == L"--inspect-import") {
            options.inspect_import = true;
        } else if (flag == L"--import-choice") {
            if (argc - index <= 2) {
                throw std::invalid_argument("--import-choice requires KEY VALUE.");
            }
            auto key = tajs::editor::utf8(argv[++index]);
            auto value = tajs::editor::utf8(argv[++index]);
            if (key.empty() || value.empty() || !options.import_decisions.emplace(key, value).second) {
                throw std::invalid_argument("Provide one nonempty choice per import key.");
            }
        } else if (flag == L"--reimport-textures") {
            options.reimport_textures = true;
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
        } else if (flag == L"--track-original") {
            options.track_original = true;
        } else if (flag == L"--replay-snapshot") {
            options.replay_snapshot = true;
        } else if (flag == L"--project-source") {
            options.project_source = true;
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
        } else if (flag == L"--revert-instance" || flag == L"--detach-instance") {
            if (++index == argc) {
                throw std::runtime_error("Scene operations expect an entity ID.");
            }
            auto const operation = flag == L"--revert-instance" ? Options::InstanceEdit::Kind::Revert : Options::InstanceEdit::Kind::Detach;
            options.edits.push_back(Options::InstanceEdit{operation, entity_id(argv[index])});
        } else if (flag == L"--set-asset-property" || flag == L"--reset-asset-property") {
            bool const set = flag == L"--set-asset-property";
            if (argc - index <= (set ? 3 : 2)) {
                throw std::runtime_error("Expected ASSET_ID PROPERTY [VALUE].");
            }
            auto const id = assets::parse_asset_id(tajs::editor::utf8(argv[++index]));
            auto       property = tajs::editor::utf8(argv[++index]);
            auto       value = set ? std::optional(tajs::editor::utf8(argv[++index])) : std::nullopt;
            auto const operation = property == "texture.compression" || property == "texture.normal_limit"
                                       ? tajs::scene::AssetOperation::SetTextureCompression
                                   : property == "geometry.weld_vertices" || property == "collision.bounds_padding_m"
                                       ? tajs::scene::AssetOperation::SetMeshBuildSetting
                                       : tajs::scene::AssetOperation::SetMaterialParameter;
            if (!set && property == "texture.compression")
                value = "automatic";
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
        } else if (flag == L"--geometry-trace") {
            capture.geometry_trace = true;
        } else if (flag == L"--interactive-publication") {
            capture.interactive_publication = true;
        } else if (flag == L"--benchmark-sun") {
            capture.benchmark_sun = true;
        } else if (flag == L"--all-scenes") {
            capture.all_scenes = true;
        } else if (flag == L"--validate") {
            capture.validation = true;
        } else if (flag == L"--no-ao") {
            capture.ambient_occlusion = false;
        } else if (flag == L"--no-gpu-culling") {
            capture.gpu_frustum_culling = false;
        } else if (flag == L"--reflections") {
            capture.screen_reflections = true;
        } else if (flag == L"--primary-visibility" || (options.experiment == Mode::Preserve && flag == L"--compare-primary-visibility")) {
            auto& target = flag == L"--primary-visibility" ? capture.primary_visibility : options.compare_primary;
            if (++index == argc || target) {
                throw std::invalid_argument("Specify each primary visibility once with raster or software_ray.");
            }
            std::wstring_view const value(argv[index]);
            if (value == L"raster") {
                target = tajs::scene::PrimaryVisibility::Raster;
            } else if (value == L"software_ray") {
                target = tajs::scene::PrimaryVisibility::SoftwareRay;
            } else {
                throw std::invalid_argument("Expected raster or software_ray for primary visibility.");
            }
        } else if (flag == L"--composable-outputs") {
            capture.viewport_outputs = true;
        } else if (flag == L"--linear") {
            capture.linear_capture = true;
        } else if (flag == L"--path-samples" || flag == L"--path-bounces" || flag == L"--size" || flag == L"--output" ||
                   flag == L"--technique" || (options.experiment == Mode::Preserve && flag == L"--compare-technique") ||
                   flag == L"--debug-light" || flag == L"--indirect-view" || flag == L"--shadow-receiver") {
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
            } else if (flag == L"--shadow-receiver") {
                if (capture.shadow_receiver) {
                    throw std::runtime_error("Specify --shadow-receiver only once.");
                }
                capture.shadow_receiver = parse_shadow_receiver(value);
            } else if (flag == L"--debug-light") {
                if (capture.debug_light)
                    throw std::invalid_argument("Specify --debug-light only once.");
                capture.debug_light = value == L"0" ? 0U : positive_number(value, 1023U, "Light slot");
            } else if (flag == L"--indirect-view") {
                auto const& names = tajs::renderer::indirect_view_names;
                auto const  it = std::ranges::find(names, editor::utf8(value));
                if (it == names.end() || it == names.begin() || capture.indirect_debug != IndirectDebug::None) {
                    throw std::invalid_argument(
                        "Expected one diffuse-weights, diffuse-radiance, specular-weights or specular-radiance after --indirect-view.");
                }
                capture.indirect_debug = static_cast<IndirectDebug>(it - names.begin());
            } else if (flag == L"--output") {
                auto const output = std::ranges::find_if(outputs, [&](auto const& item) { return value == item.file_stem; });
                if (output == outputs.end()) {
                    throw std::runtime_error("Unknown capture output. Use path-reference for raw path tracing.");
                }
                auto const selected = static_cast<Output>(output - outputs.begin());
                if (options.experiment == Mode::Preserve) {
                    if (!std::ranges::contains(capture::diagnostic_outputs, selected) ||
                        std::ranges::contains(options.diagnostics, selected)) {
                        throw std::invalid_argument(
                            "Select each experiment diagnostic once. Lighting, depth and entity IDs are always included.");
                    }
                    options.diagnostics.push_back(selected);
                } else {
                    repeated_selector = repeated_selector || capture.output.has_value();
                    capture.output = selected;
                }
            } else {
                auto const technique = std::ranges::find_if(techniques, [&](auto const& item) { return value == item.file_stem; });
                if (technique == techniques.end()) {
                    throw std::runtime_error("Expected hard, filtered, soft, ray, or off after --technique.");
                }
                auto& target = flag == L"--technique" ? capture.technique : options.compare_shadows;
                repeated_selector = repeated_selector || target.has_value();
                target = static_cast<Technique>(technique - techniques.begin());
            }
        } else if (flag == L"--timings") {
            capture.timings = true;
        } else if (flag == L"--help") {
            options.help = true;
        } else if (flag == L"--editor") {
            options.editor = true;
        } else if (flag == L"--validate-project") {
            options.validate_project = true;
        } else {
            throw std::runtime_error("Unknown argument. Run TajsEngine --help.");
        }
    }
    if (options.experiment != Mode::None) {
        if (capture.input.empty() || capture.capture_directory.empty() || repeated_selector) {
            throw std::invalid_argument("An experiment requires one input and a new --capture-dir.");
        }
        if (capture.debug_light && !std::ranges::contains(options.diagnostics, Output::ShadowVisibility)) {
            throw std::invalid_argument("Select --output shadow-visibility before choosing a light slot.");
        }
    }
    if (auto const& receiver = capture.shadow_receiver) {
        if (repeated_selector || capture.output != Output::Lighting || !capture.technique || capture.technique == Technique::Off ||
            capture.report_path.empty()) {
            throw std::runtime_error("--shadow-receiver requires --output lighting, --technique hard|filtered|soft|ray "
                                     "and --capture-report FILE exactly once each.");
        }
        if (capture.path_samples || capture.indirect_debug != IndirectDebug::None || capture.all_scenes) {
            throw std::runtime_error("--shadow-receiver cannot be combined with --path-samples, --indirect-view or --all-scenes.");
        }
        if (receiver->x >= capture.width || receiver->y >= capture.height) {
            throw std::runtime_error("--shadow-receiver pixel lies outside the capture size.");
        }
    }
    // With no explicit project, resolve CLI paths before discovering the owning project.
    if (options.native_project.empty() && !capture.input.empty()) {
        capture.input = std::filesystem::absolute(capture.input);
        if (!options.save_scene.empty()) {
            options.save_scene = std::filesystem::absolute(options.save_scene);
        }
    }
    if (capture.frame_bounds && !capture.camera_route.empty())
        throw std::invalid_argument("Choose bounds framing or a camera route.");
    return options;
}

bool has_capture_options(capture::CaptureOptions const& capture) {
    return capture.geometry_trace || capture.interactive_publication || capture.benchmark_sun || capture.all_scenes ||
           capture.frame_bounds || !capture.report_path.empty() || !capture.camera_route.empty() || capture.viewport_outputs ||
           capture.primary_visibility || capture.linear_capture || capture.path_samples != 0 || capture.path_bounces ||
           capture.debug_light || capture.technique || capture.output || capture.camera_entity ||
           capture.indirect_debug != IndirectDebug::None || capture.shadow_receiver || capture.width != 1280 || capture.height != 720;
}

void write_usage() {
    std::cout
        << "TajsEngine --experiment --open SCENE_OR_PROJECT --capture-dir NEW_DIRECTORY [--size WIDTHxHEIGHT] [--capture-camera ID|bounds] [--primary-visibility raster|software_ray] [--compare-primary-visibility METHOD] [--technique METHOD] [--compare-technique METHOD] [--output base-color|normals|uv0|emission|shadow-visibility|triangle-identity] [--debug-light SLOT] [--validate]\n"
        << "TajsEngine --replay-experiment DIRECTORY --capture-dir NEW_DIRECTORY [--validate]\n";
    std::cout << "TajsEngine  (project launcher)\n";
    std::cout << "TajsEngine --editor [--open FILE] [--validate]\n";
    std::cout << "TajsEngine --ui-gallery [--ui-script FILE] [--validate]\n";
    std::cout << "TajsEngine --diagnostics {inspect|compare|export|recover} ...\n"
              << "TajsEngine --diagnostics-probe NEW_SESSION_DIRECTORY\n"
              << "TajsEngine --diagnostics-probe --overhead {control|native|tracy} [cpu_scope_pair|cpu_scope_and_frame]\n"
              << "TajsEngine --benchmark-ecs [--scene] [ENTITY_COUNT [ITERATIONS]]\n"
              << "TajsEngine --gltf-runtime-probe PROJECT COMPOSITION_ID REPORT\n"
              << "TajsEngine --gltf-render-probe MANIFEST\n";
#if defined(TAJS_WITH_NATIVE_TESTS)
    std::cout << "TajsEngine --test [--gtest_list_tests | --gtest_filter=PATTERN] "
                 "[--test-validation=api|gpu] [--test-artifacts DIRECTORY]\n";
#endif
    std::cout
        << "TajsEngine [--open FILE] [--capture-dir DIRECTORY] [--capture-report FILE] [--all-scenes] [--validate] [--no-ao] [--no-gpu-culling] [--reflections] [--timings] [--linear] [--path-samples COUNT] [--path-bounces COUNT] [--size WIDTHxHEIGHT] [--technique NAME] [--output NAME | --composable-outputs] [--primary-visibility raster|software_ray]\n";
    std::cout << "Capture camera: --capture-camera ENTITY|bounds (default: Scene runtime camera, then lowest camera entity ID)\n";
    std::cout << "Shadow diagnostics: --shadow-receiver X,Y,LIGHT --output lighting --technique hard|filtered|soft|ray "
                 "--capture-report FILE (zero-based pixel from top left and evaluated light slot, opaque or masked surface, "
                 "last pose on a camera route)\n";
    std::cout
        << "Use --output shadow-visibility --debug-light SLOT for a zero-based light slot. Indirect diagnostics require --output lighting. Use --indirect-view diffuse-weights|diffuse-radiance|specular-weights|specular-radiance. Add --linear for PFM.\n";
    std::cout
        << "Geometry diagnostics: --geometry-trace --capture-report FILE (single raster visibility capture)\n"
        << "Camera motion: --camera-route FILE.json [--interactive-publication] --capture-report FILE --output lighting --technique NAME "
           "(poses or null entries for stationary frames, final image only)\n  --benchmark-sun replaces analytic lights with a fixed sun for camera routes\n";
    std::cout << "TajsEngine --open FILE --set-property ENTITY PROPERTY VALUE [--reset-property ENTITY PROPERTY] --save-scene FILE\n";
    std::cout << "TajsEngine --list-properties\n";
    std::cout << "TajsEngine --open FILE.tproject --list-entities\n";
    std::cout << "TajsEngine --open FILE.tproject|FILE.tscene --export-glb NEW_FILE.glb\n";
    std::cout << "  Saves visible triangles and basic PBR materials as a static snapshot. Never replaces existing files.\n";
    std::cout << "TajsEngine --open FILE.tproject|FILE.tscene --export-caustics NEW_FILE.pfm\n";
    std::cout << "  CPU photon estimate of caustics alone from the first active directional light. Writes linear RGB.\n";
    std::cout
        << "TajsEngine --storage repair-sources FILE.tproject OLD_PATH NEW_PATH\n"
        << "TajsEngine --storage verify|compact|paths|documents FILE.tproject | read VIRTUAL_PATH | object FILE.tproject SHA256 | mesh-stream FILE.tproject IMPORTER\n";
    std::cout << "TajsEngine --validate-project --project FILE.tproject\n";
    std::cout << "TajsEngine --open FILE.tscene --revert-instance ENTITY --save-scene FILE.tscene\n";
    std::cout << "TajsEngine --open FILE.tscene --detach-instance ENTITY --save-scene FILE.tscene\n";
    std::cout << "TajsEngine --open FILE.tproject --list-render-settings\n";
    std::cout << "TajsEngine --list-setting-schema\n";
    std::cout << "TajsEngine --graphics-info [--validate]\n";
    std::cout << "TajsEngine --diagnostics-info | --diagnostics-ags-info ABSOLUTE_DLL_PATH\n";
    std::cout << "TajsEngine --diagnostics-compare SESSION_A SESSION_B\n";
    std::cout
        << "TajsEngine --open FILE --diagnostics-session NEW_DIRECTORY [--diagnostics-duration-ms MS] [--diagnostics-context cache_state=warm]\n";
    std::cout << "TajsEngine --open FILE.tproject --list-diagnostics-settings\n";
    std::cout << "TajsEngine --project FILE.tproject --set-diagnostics-setting KEY VALUE [--reset-diagnostics-setting KEY]\n";
    std::cout << "TajsEngine --project FILE.tproject --init-project NAME [--content-root DIRECTORY]...\n";
    std::cout << "TajsEngine --project FILE.tproject [--list-assets] [--import-asset FILE] [--set-asset-property ID PROPERTY VALUE]\n";
    std::cout
        << "TajsEngine --project FILE.tproject --import-asset FILE [--import-destination PROJECT_RELATIVE_FOLDER] [--project-source] [--allow-missing-textures]\n";
    std::cout
        << "TajsEngine --project FILE.tproject --reimport-textures  (apply automatic policy to embedded imported images)\n"
        << "TajsEngine --project FILE.tproject --reimport-asset ASSET_ID [--replay-snapshot] [--project-source | --track-original] [--replace-imported-hierarchy] [--allow-index-matches] [--allow-missing-textures]\n";
    std::cout
        << "TajsEngine --project FILE.tproject --relink-source ASSET_ID FILE [--project-source] [--replace-imported-hierarchy] [--allow-index-matches] [--allow-missing-textures]\n";
    std::cout
        << "Use --inspect-import with a model or image import, reimport or relink for a dry run. Repeat --import-choice KEY VALUE to resolve review rows.\n";
    std::cout
        << "TajsEngine --project FILE.tproject --set-asset-property TEXTURE_ID texture.compression automatic|normal_error|none|bc1|bc3|bc4|bc5|bc5_metallic_roughness|bc7\n";
    std::cout << "TajsEngine --project FILE.tproject --set-asset-property TEXTURE_ID texture.normal_limit DEGREES\n";
    std::cout << "TajsEngine --project FILE.tproject --set-material-texture MATERIAL_ID PROPERTY TEXTURE_ID\n";
    std::cout << "TajsEngine --project FILE.tproject --clear-material-texture MATERIAL_ID PROPERTY\n";
    std::cout << "TajsEngine --project FILE.tproject --reset-material-texture MATERIAL_ID PROPERTY\n";
    std::cout << "TajsEngine --project FILE.tproject --find-references ASSET_ID\n";
    std::cout << "TajsEngine --project FILE.tproject --set-render-setting KEY VALUE [--reset-render-setting KEY]\n";
    std::cout << "TajsEngine --project FILE.tproject --place-asset ID [--open FILE.tscene] --save-scene FILE.tscene\n";
    std::cout << "TajsEngine --ui-script FILE [--open FILE] [--validate]\n";
    std::cout << "Open a .tproject or .tscene. Import glTF, GLB, OBJ, or FBX as project assets. Save Scenes in a project content root.\n";
}

} // namespace tajs::application
