#include "engine/graphics/diagnostics/gpu_counters.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/project/native_project.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/platform/diagnostics/clock.h"

#include <nlohmann/json.hpp>
#include <chrono>
#include <fstream>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>

namespace {
using Json = nlohmann::json;
struct Options {
    std::filesystem::path    library, scene, assets, output;
    std::string              driver_package;
    std::vector<std::string> counters;
    unsigned                 width = 640, height = 480, bounces = 3, max_passes = 1;
    bool                     qualified = false, enumerate = false, path_lighting = false;
};
unsigned number(wchar_t const* value, unsigned maximum) {
    std::wstring_view text(value);
    if (text.empty() || text.find_first_not_of(L"0123456789") != text.npos || text.size() > 8) {
        throw std::invalid_argument("Expected a positive integer");
    }
    auto parsed = std::stoul(std::wstring(text));
    if (parsed == 0 || parsed > maximum) {
        throw std::invalid_argument("Integer outside supported bounds");
    }
    return static_cast<unsigned>(parsed);
}
std::string ascii(wchar_t const* value) {
    std::string result;
    for (wchar_t c : std::wstring_view(value)) {
        if (c < 32 || c > 126) {
            throw std::invalid_argument("Counter names and driver version must be ASCII");
        }
        result += static_cast<char>(c);
    }
    return result;
}
Json description(tajs::graphics::GpuCounterDescription const& value) {
    return {{"index", value.index}, {"name", value.name},       {"description", value.description}, {"group", value.group},
            {"unit", value.unit},   {"uuid_bytes", value.uuid}, {"data_type", value.data_type},     {"sample_type", value.sample_type}};
}
void write_report(std::filesystem::path const& path, Json const& report) {
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path());
    }
    auto temporary = path;
    temporary += L".writing";
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << report.dump(2) << '\n';
    out.close();
    std::filesystem::rename(temporary, path);
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    Options options;
    Json    report = {{"schema_version", 1},
                      {"kind", "tajs_gpu_counters"},
                      {"status", "partial"},
                      {"clock_policy", "none"},
                      {"timing_scope", "instrumented counter capture, not baseline timing"}};
    try {
        tajs::platform::diagnostics::install_native_clock();
        if (argc == 1 || std::wstring_view(argv[1]) == L"--help") {
            std::cout << "TajsGpuCounters --library ABSOLUTE_DLL --driver-qualified --driver-package VERSION --output NEW_JSON\n"
                         "  --enumerate | --scene LEVEL_OR_PROJECT --counter NAME [--counter NAME...]\n"
                         "  [--assets DIR] [--width 640] [--height 480] [--bounces 3] [--max-passes 1] [--path-lighting]\n"
                         "Runs on the GPU. Do not run during another GPU workload. RX5000 driver qualification is required.\n"
                         "Multipass capture reconstructs a fresh first-sample renderer per pass and checks exact raw output identity.\n";
            return 0;
        }
        if (argc == 2 && std::wstring_view(argv[1]) == L"--backend-info") {
            std::cout << Json{{"compiled", tajs::graphics::GpuCounters::compiled()},
                              {"driver_qualified", false},
                              {"clock_policy", "none"},
                              {"default_max_passes", 1}}
                             .dump(2)
                      << '\n';
            return 0;
        }
        for (int i = 1; i < argc; ++i) {
            std::wstring_view flag(argv[i]);
            if (flag == L"--driver-qualified") {
                options.qualified = true;
                continue;
            }
            if (flag == L"--enumerate") {
                options.enumerate = true;
                continue;
            }
            if (flag == L"--path-lighting") {
                options.path_lighting = true;
                continue;
            }
            if (++i == argc) {
                throw std::invalid_argument("Missing option value");
            }
            if (flag == L"--library") {
                options.library = argv[i];
            } else if (flag == L"--scene") {
                options.scene = argv[i];
            } else if (flag == L"--assets") {
                options.assets = argv[i];
            } else if (flag == L"--output") {
                options.output = argv[i];
            } else if (flag == L"--driver-package") {
                options.driver_package = ascii(argv[i]);
            } else if (flag == L"--counter") {
                options.counters.push_back(ascii(argv[i]));
            } else if (flag == L"--width") {
                options.width = number(argv[i], 8192);
            } else if (flag == L"--height") {
                options.height = number(argv[i], 8192);
            } else if (flag == L"--bounces") {
                options.bounces = number(argv[i], tajs::scene::RenderSettings::max_path_bounces);
            } else if (flag == L"--max-passes") {
                options.max_passes = number(argv[i], 64);
            } else {
                throw std::invalid_argument("Unknown GPU counter worker option");
            }
        }
        if (!options.qualified || options.driver_package.empty()) {
            throw std::invalid_argument(
                "This optional backend requires a qualified driver and its exact package version; RX5000 has a documented TDR issue on newer drivers");
        }
        if (options.output.empty() || std::filesystem::exists(options.output) ||
            std::filesystem::exists(options.output.wstring() + L".writing")) {
            throw std::invalid_argument("Specify a new output JSON path");
        }
        if (!options.enumerate && (options.scene.empty() || options.counters.empty())) {
            throw std::invalid_argument("Capture requires a native scene and counter names");
        }
        if (options.assets.empty()) {
            options.assets = std::filesystem::absolute(argv[0]).parent_path() / "assets";
        }
        report["driver_package_user_qualified"] = options.driver_package;
        report["library"] = options.library.string();
        // Initialization precedes queue creation. The shutdown guard precedes device
        // destruction on every exit path. The counters owner then outlives Device
        // so global GpaDestroy runs only after the device and queues are released.
        tajs::graphics::GpuCounters           counters(options.library);
        std::optional<tajs::graphics::Device> device;
        struct Shutdown {
            explicit Shutdown(tajs::graphics::GpuCounters& owner) : counters(owner) {}
            Shutdown(Shutdown const&) = delete;
            Shutdown& operator=(Shutdown const&) = delete;
            ~Shutdown() { counters.close(); }
            tajs::graphics::GpuCounters& counters;
        } shutdown{counters};
        device.emplace(false, tajs::graphics::ValidationMode::Default);
        counters.open(device->native());
        report["gpa_version"] = counters.version();
        auto luid = device->native().GetAdapterLuid();
        report["adapter_luid"] = {luid.LowPart, luid.HighPart};
        if (options.enumerate) {
            report["counters"] = Json::array();
            for (auto const& counter : counters.enumerate()) {
                report["counters"].push_back(description(counter));
            }
        } else {
            unsigned passes = counters.select(options.counters);
            if (passes == 0 || passes > options.max_passes) {
                throw std::runtime_error("Counter selection exceeds the requested replay pass limit");
            }
            auto path = std::filesystem::absolute(options.scene);
            if (tajs::scene::is_native_project(path)) {
                path = tajs::scene::NativeProject(path).startup_scene();
            }
            auto opened = tajs::scene::open_scene(path);
            auto world = tajs::scene::extract_render_world(opened.document, opened.assets);
            auto camera = world.camera;
            auto frame = tajs::renderer::frame_options(opened.render_settings);
            frame.output = options.path_lighting ? tajs::renderer::Output::Lighting : tajs::renderer::Output::PathReference;
            frame.path_transport = true;
            frame.reference_samples = 1;
            frame.reference_samples_per_frame = 1;
            frame.reference_bounces = options.bounces;
            frame.continuous_reference = false;
            frame.temporal_antialiasing = false;
            frame.reference_denoise = false;
            frame.fsr_quality = 0;
            frame.frame_generation = false;
            frame.diffuse_probes = false;
            report["scene"] = path.string();
            report["render_settings"] = tajs::scene::encode_render_settings(opened.render_settings);
            report["workload"] = {{"output", options.path_lighting ? "path-lighting" : "path-reference"},
                                  {"width", options.width},
                                  {"height", options.height},
                                  {"bounces", options.bounces},
                                  {"sample_begin", 0},
                                  {"sample_end", 1},
                                  {"temporal_aa", false},
                                  {"denoise", false},
                                  {"fsr", false},
                                  {"frame_generation", false},
                                  {"probes", false}};
            report["passes"] = passes;
            report["replay"] =
                "fresh renderer and histories, same immutable CPU world/camera/settings, first sample, exact raw-output comparison";
            report["pass_output_sha256"] = Json::array();
            std::string expected;
            counters.begin();
            for (unsigned pass = 0; pass < passes; ++pass) {
                tajs::renderer::Renderer renderer(*device, options.assets, {}, frame.descriptor_binding,
                                                  tajs::renderer::RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
                renderer.resize(options.width, options.height);
                auto const uploads = renderer.set_world(world, true);
                renderer.prepare(camera, frame);
                auto& list = device->begin();
                counters.begin_sample(list, pass);
                renderer.record(camera, frame);
                counters.end_sample();
                device->submit(true);
                if (!renderer.frame_plan().available()) {
                    throw std::runtime_error("Selected path workload is unavailable");
                }
                auto const& effective = renderer.frame_plan().effective;
                auto const& rays = effective.ray_build;
                Json const  layout{{"mesh_builder", tajs::scene::ray_build_names.at(static_cast<unsigned>(rays.build))},
                                   {"instance_builder", tajs::scene::ray_build_names.at(static_cast<unsigned>(rays.instance_build))},
                                   {"traversal", tajs::scene::ray_traversal_names.at(static_cast<unsigned>(rays.traversal))},
                                   {"split_ray_triangles", rays.split_triangles},
                                   {"gpu_binary_bvh", rays.gpu_binary},
                                   {"gpu_meshes", uploads.ray_gpu_meshes},
                                   {"gpu_fallback_meshes", uploads.ray_gpu_fallback_meshes},
                                   {"split_poses", effective.ray_geometry_mode == tajs::scene::RayGeometryMode::SplitDeformations},
                                   {"async_software_blas", rays.asynchronous},
                                   {"atlas_meshes", uploads.ray_atlas_meshes},
                                   {"single_leaves", uploads.ray_atlas_single_leaves},
                                   {"binary_fallbacks", uploads.ray_atlas_binary_fallbacks},
                                   {"atlas_node_bytes", uploads.ray_atlas_node_bytes},
                                   {"atlas_triangle_bytes", uploads.ray_atlas_triangle_bytes}};
                if (pass == 0) {
                    report["workload"]["effective_ray_layout"] = layout;
                } else if (report.at("workload").at("effective_ray_layout") != layout) {
                    throw std::runtime_error("Ray layouts differ between counter passes");
                }
                auto image = renderer.capture_linear(frame.output);
                auto bytes = std::span(reinterpret_cast<std::uint8_t const*>(image.pixels.data()), image.pixels.size() * sizeof(float));
                auto hash = tajs::assets::hash_asset_bytes(bytes);
                report["pass_output_sha256"].push_back(hash);
                if (pass == 0) {
                    expected = hash;
                } else if (expected != hash) {
                    throw std::runtime_error("Replay outputs differ; refusing to publish combined counters");
                }
            }
            counters.end();
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!counters.ready()) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    throw std::runtime_error("GPU counter result timed out");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            report["results"] = Json::array();
            for (auto const& value : counters.values()) {
                auto record = description(value.counter);
                record["value"] = value.is_integer ? Json(value.integer) : Json(value.value);
                report["results"].push_back(std::move(record));
            }
        }
        report["status"] = "complete";
        write_report(options.output, report);
        std::cout << options.output.string() << '\n';
        return 0;
    } catch (std::exception const& error) {
        report["status"] = "error";
        report["error"] = error.what();
        if (!options.output.empty() && !std::filesystem::exists(options.output)) {
            try {
                write_report(options.output, report);
            } catch (...) {
            }
        }
        std::cerr << error.what() << '\n';
        return 1;
    }
}
