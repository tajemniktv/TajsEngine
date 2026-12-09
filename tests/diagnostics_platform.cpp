#include "engine/core/diagnostics/session.h"
#include "engine/platform/diagnostics/artifact_identity.h"
#include "engine/platform/diagnostics/clock.h"
#include "engine/platform/diagnostics/failure_bundle.h"
#include "engine/platform/diagnostics/process_metrics.h"

#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, char const* reason) {
    if (!value)
        throw std::runtime_error(reason);
}
void write(std::filesystem::path const& path, std::string_view bytes) {
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << bytes;
}
std::string path_text(std::filesystem::path const& path) {
    auto text = path.generic_u8string();
    return {reinterpret_cast<char const*>(text.data()), text.size()};
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        using namespace tajs;
        require(argc == 2, "Provide a temporary test root");
        require(platform::diagnostics::install_native_clock(), "Native clock must install before recording");
        auto root = std::filesystem::path(argv[1]) / std::to_string(diagnostics::now());
        require(std::filesystem::create_directories(root / "project" / "Bulk"), "Fresh fixture directory required");
        std::filesystem::create_directory(root / "shaders");
        write(root / "engine.bin", "abc");
        require(platform::diagnostics::file_sha256(root / "engine.bin") ==
                    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                "Native BCrypt SHA-256 must match the known abc vector");
        auto writable = CreateFileW((root / "engine.bin").c_str(), GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        require(writable != INVALID_HANDLE_VALUE, "Writable identity fixture handle required");
        bool writable_rejected = false;
        try {
            static_cast<void>(platform::diagnostics::file_sha256(root / "engine.bin"));
        } catch (std::runtime_error const&) {
            writable_rejected = true;
        }
        CloseHandle(writable);
        require(writable_rejected, "An open writer must prevent a false stable-handle artifact identity");
        write(root / "shaders" / "stage.dxil", "fixture identity only; not executable shader code");
        write(root / "project" / "scene.tlevel", "{}");
        write(root / "project" / "Bulk" / "payload.bin", "first payload");
        diagnostics::CaptureManifest manifest;
        manifest.metadata["executable_path"] = path_text(root / "engine.bin");
        manifest.metadata["shader_directory"] = path_text(root / "shaders");
        manifest.metadata["project_directory"] = path_text(root / "project");
        platform::diagnostics::enrich_manifest(manifest);
        auto before = manifest.metadata.at("project_sha256");
        require(before.size() == 64 && manifest.metadata.at("shader_sha256").size() == 64, "Native artifact identities required");
        write(root / "project" / "Bulk" / "payload.bin", "different payload");
        platform::diagnostics::enrich_manifest(manifest);
        require(manifest.metadata.at("project_sha256") != before, "Bulk content must change project identity");
        manifest.metadata["project_directory"] = path_text(root / "missing");
        platform::diagnostics::enrich_manifest(manifest);
        require(!manifest.metadata.contains("project_sha256") && !manifest.workload.contains("scene_content_sha256"),
                "Failed hashing must not preserve a stale exact identity");
        manifest.metadata["project_directory"] = path_text(root / "project");
        platform::diagnostics::enrich_manifest(manifest);
        manifest.metadata.erase("project_directory");
        manifest.metadata["shader_directory"].clear();
        manifest.metadata.erase("executable_path");
        platform::diagnostics::enrich_manifest(manifest);
        require(!manifest.metadata.contains("project_sha256") && !manifest.metadata.contains("project_sha256_error") &&
                    !manifest.metadata.contains("shader_sha256") && !manifest.metadata.contains("executable_sha256") &&
                    !manifest.workload.contains("scene_content_sha256"),
                "Removed or cleared identity paths clear all derived digests and stale errors");

        platform::ProcessMetricsSampler sampler;
        auto                            first = sampler.sample();
        require(first.memory_valid && first.private_commit_bytes != 0 && first.working_set_bytes != 0,
                "Process memory signals must be available without a GPU device");
        require(!first.cpu_core_percent && first.end_qpc >= first.begin_qpc && first.qpc_frequency > 0,
                "First process sample has no invented CPU delta");

        diagnostics::Settings settings;
        settings.event_capacity = 64;
        settings.capture_event_limit = 16;
        diagnostics::recorder().configure(settings);
        for (unsigned i = 0; i < 40; ++i)
            diagnostics::instant("Failure fixture history");
        std::string error;
        for (unsigned i = 0; i < 1000; ++i)
            error += "\xc5\x82\xf0\x9f\x99\x82";
        require(platform::diagnostics::write_failure_bundle(root / "failure", error), "Failure export must honor bounded capture settings");
        bool rejected = false;
        try {
            static_cast<void>(diagnostics::read_session(root / "failure"));
        } catch (std::invalid_argument const&) {
            rejected = true;
        }
        require(rejected, "Incomplete failure sessions must not be accepted as complete captures");
        auto failed = diagnostics::read_session(root / "failure", 128ULL * 1024 * 1024, true);
        require(!failed.complete && failed.truncated && failed.trigger == failed.end && failed.events.size() == 16 &&
                    failed.dropped_events > 0,
                "Explicit failure inspection must retain honest bounds and completeness");
        require(failed.manifest.metadata.at("failure_text_truncated") == "true", "Long UTF-8 failure text must report truncation");
        require(failed.statistics_begin.events_published == failed.statistics_end.events_published &&
                    failed.statistics_begin.events_overwritten == failed.statistics_end.events_overwritten,
                "Failure snapshot statistics are point-in-time endpoints, not lifetime-as-interval deltas");
        std::filesystem::remove_all(root);
        std::cout << "Native diagnostics platform contracts passed; no GPU device created.\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
