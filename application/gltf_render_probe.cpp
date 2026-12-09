#include "application/commands.h"
#include "application/profiling.h"
#include "tools/capture/capture.h"
#include "tools/capture/source_model.h"
#include "engine/assets/derived_data.h"
#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"
#include "engine/platform/png.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/render_world.h"
#include "thirdparty/nlohmann/json.hpp"

#include <objbase.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace tajs;
using Json = nlohmann::json;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

fs::path read_path(Json const& value) {
    auto const text = value.get<std::string>();
    return fs::path(std::u8string(reinterpret_cast<char8_t const*>(text.data()), text.size()));
}

std::string path_text(fs::path const& path) {
    auto const text = path.generic_u8string();
    return {reinterpret_cast<char const*>(text.data()), text.size()};
}

void write_json(fs::path const& path, Json const& value) {
    platform::write_atomic_file(path, [&](std::ostream& stream) { stream << value.dump(2) << '\n'; });
}

double seconds(Clock::time_point since) { return std::chrono::duration<double>(Clock::now() - since).count(); }

Json hardware_details(graphics::Device& device) {
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    graphics::check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Inspect render-probe adapter");
    auto const luid = device.native().GetAdapterLuid();
    graphics::check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "Find render-probe adapter");
    DXGI_ADAPTER_DESC1 description{};
    graphics::check(adapter->GetDesc1(&description), "Read render-probe adapter");
    if ((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0U) {
        throw std::runtime_error("The glTF hardware render probe selected a software adapter.");
    }
    auto const& capabilities = device.capabilities();
    return {{"hardware", true},
            {"vendor_id", description.VendorId},
            {"device_id", description.DeviceId},
            {"dedicated_video_memory_bytes", description.DedicatedVideoMemory},
            {"adapter_luid", {luid.LowPart, luid.HighPart}},
            {"shader_model", static_cast<unsigned>(capabilities.shader_model)},
            {"binding_tier", static_cast<unsigned>(capabilities.resource_binding)},
            {"direct_heap_indexing", capabilities.direct_heap_indexing},
            {"gpu_descriptor_copy", capabilities.gpu_descriptor_copy}};
}
} // namespace

int tajs::application::run_gltf_render_probe(int argc, wchar_t** argv) {
    try {
        if (argc != 2) {
            throw std::invalid_argument("Expected a glTF render-probe manifest JSON file.");
        }
        std::ifstream input(argv[1], std::ios::binary);
        if (!input) {
            throw std::runtime_error("Could not open the render-probe manifest.");
        }
        auto const manifest = Json::parse(input);
        if (manifest.at("schema_version") != 1) {
            throw std::invalid_argument("Unsupported render-probe manifest version.");
        }
        auto const directory = fs::absolute(read_path(manifest.at("batch_directory")));
        auto const shaders = fs::absolute(read_path(manifest.at("shader_assets")));
        auto const width = manifest.at("width").get<unsigned>();
        auto const height = manifest.at("height").get<unsigned>();
        auto const mode = manifest.at("mode").get<std::string>();
        if (width == 0U || height == 0U || width > 4096U || height > 4096U || (mode != "lighting" && mode != "path")) {
            throw std::invalid_argument("A render probe requires a supported size and lighting/path mode.");
        }
        TracyRuntime tracy;
        auto const   state_path = directory / "state.json";
        auto const   state = [&](std::string_view stage, std::string_view phase, std::string_view key = {}) {
            write_json(state_path, {{"schema_version", 1}, {"stage", stage}, {"phase", phase}, {"key", key}});
        };
        if (!core::open_log(directory / "startup.log", core::LogLevel::Info)) {
            throw std::runtime_error("Could not create the isolated render-probe log.");
        }
        state("startup", "device");
        graphics::check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize render-probe image codecs");
        struct ComScope {
            ~ComScope() { CoUninitialize(); }
        } com;
        assets::set_derived_data_options({.directory = fs::absolute(read_path(manifest.at("derived_cache")))});
        auto const       startup = Clock::now();
        graphics::Device device(false, manifest.value("gpu_validation", false));
        auto const       backend = hardware_details(device);
        write_json(directory / "backend.json", backend);
        state("startup", "renderer");
        auto               resources = std::make_shared<renderer::RenderResources>(device);
        renderer::Renderer viewer(device, shaders, resources);
        viewer.resize(width, height);
        write_json(directory / "startup.json", {{"status", "passed"}, {"seconds", seconds(startup)}, {"backend", backend}});
        renderer::FrameOptions frame;
        frame.output = mode == "path" ? renderer::Output::PathReference : renderer::Output::Lighting;
        frame.technique = renderer::Technique::Hard;
        frame.ambient_occlusion = false;
        frame.reference_samples = 1U;
        frame.reference_bounces = 1U;
        frame.reference_samples_per_frame = 1U;
        frame.continuous_reference = false;
        unsigned failures = 0U;
        for (auto const& sample : manifest.at("samples")) {
            auto const key = sample.at("key").get<std::string>();
            auto const source = fs::absolute(read_path(sample.at("source")));
            auto const destination = fs::absolute(read_path(sample.at("directory")));
            auto const started = Clock::now();
            state("sample", "import", key);
            if (!core::open_log(destination / "engine.log", core::LogLevel::Info)) {
                throw std::runtime_error("Could not open a sample's isolated render log.");
            }
            std::cout << "Rendering " << sample.at("relative_path").get<std::string>() << '\n' << std::flush;
            Json             result{{"schema_version", 1}, {"key", key}, {"source", path_text(source)}, {"backend", backend}};
            bool             restart_required = false;
            std::string_view phase = "import";
            try {
                // Use exactly the source framing/import path used by TajsEngine
                // --open <model> --capture-dir. No source or project is written.
                auto const opened = capture::open_source_model(source);
                auto       world = scene::extract_render_world(opened.document, opened.assets);
                auto const camera = world.camera;
                result["import_seconds"] = seconds(started);
                phase = "upload";
                state("sample", "upload", key);
                auto const upload_start = Clock::now();
                auto const uploads = viewer.set_world(std::move(world), mode == "path");
                viewer.reset_surface_history();
                result["upload_seconds"] = seconds(upload_start);
                phase = "draw";
                state("sample", "draw", key);
                auto const draw_start = Clock::now();
                viewer.draw(camera, frame);
                if (!viewer.frame_plan().available()) {
                    throw std::runtime_error("The requested sample output has no effective renderer provider.");
                }
                result["draw_seconds"] = seconds(draw_start);
                phase = "readback";
                state("sample", "readback", key);
                auto const display = destination / "lighting.png";
                auto const linear = destination / "lighting.pfm";
                platform::write_png(display, width, height, viewer.capture());
                platform::write_pfm(linear, viewer.capture_linear(frame.output));
                capture::FrameReport   captured{.plan = viewer.frame_plan(),
                                                .timings = viewer.timings(),
                                                .samples_per_pixel = mode == "path" ? std::optional{viewer.path_samples()} : std::nullopt,
                                                .display = display,
                                                .linear = linear,
                                                .camera = camera,
                                                .upscaling = viewer.upscaling_status()};
                capture::SceneReport   scene_report{.path = source,
                                                    .entities = opened.document.size(),
                                                    .uploads = uploads,
                                                    .local_memory = device.video_memory_budget(),
                                                    .staging = device.upload_staging_stats(),
                                                    .captures = {std::move(captured)}};
                capture::CaptureReport report{.width = width, .height = height, .scenes = {std::move(scene_report)}};
                auto const             report_path = destination / "capture.json";
                platform::write_atomic_file(report_path, [&](std::ostream& stream) { capture::write_capture_report(stream, report); });
                result.update({{"status", "passed"}, {"capture_report", path_text(report_path)}});
            } catch (std::exception const& error) {
                ++failures;
                result.update({{"status", "failed"}, {"phase", phase}, {"error", error.what()}});
                restart_required = phase != "import";
                core::log(core::LogLevel::Error, "render_probe", error.what());
            }
            result["seconds"] = seconds(started);
            write_json(destination / "probe-result.json", result);
            if (restart_required) {
                throw std::runtime_error("A failed GPU publication or capture requires a fresh probe process for remaining sources.");
            }
            // Readback has completed the sample. Drop its publication before the
            // next source is loaded, while retaining the expensive pipelines.
            state("cleanup", "retire_sample", key);
            graphics::check(device.native().GetDeviceRemovedReason(), "Render-probe device health");
            static_cast<void>(viewer.set_world({}, false));
            device.wait_idle();
            resources->prune();
        }
        state("complete", "finished");
        return failures == 0U ? 0 : 1;
    } catch (std::exception const& error) {
        core::log(core::LogLevel::Error, "render_probe", error.what());
        std::cerr << error.what() << '\n';
        return 2;
    }
}
