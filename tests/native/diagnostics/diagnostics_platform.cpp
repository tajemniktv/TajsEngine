#include "tests/support/environment.h"
#include "engine/project/native_project.h"
#include "engine/core/diagnostics/session.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/project/project_identity.h"
#include "engine/platform/diagnostics/artifact_identity.h"
#include "engine/platform/diagnostics/clock.h"
#include "engine/platform/diagnostics/failure_bundle.h"
#include "engine/platform/diagnostics/process_metrics.h"

#include <windows.h>
#include <dxgi.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using tajs::test::require;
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

TEST(DiagnosticsPlatform, Contracts) {
    if (tajs::test::execute_in_fresh_process())
        return;
    tajs::test::TestDirectory temp;
    using namespace tajs;
    require(platform::diagnostics::install_native_clock(), "Native clock must install before recording");
    auto root = std::filesystem::path(temp.path()) / std::to_string(diagnostics::now());
    require(std::filesystem::create_directories(root / "project" / "Packs"), "Fresh fixture directory required");
    std::filesystem::create_directory(root / "shaders");
    write(root / "engine.bin", "abc");
    require(platform::diagnostics::file_sha256(root / "engine.bin") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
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
    auto const file = root / "project" / "Study.tproject";
    scene::create_native_project(file, "Study");
    diagnostics::CaptureManifest manifest;
    manifest.metadata["executable_path"] = path_text(root / "engine.bin");
    manifest.metadata["shader_directory"] = path_text(root / "shaders");
    manifest.metadata["project_directory"] = path_text(root / "project");
    tajs::project::enrich_manifest(manifest);
    auto before = manifest.metadata.at("project_sha256");
    require(before.size() == 64 && manifest.metadata.at("shader_sha256").size() == 64, "Native artifact identities required");
    project::compact_catalog(file);
    {
        scene::NativeProject live(file);
        tajs::project::enrich_manifest(manifest);
        EXPECT_EQ(manifest.metadata.at("project_sha256"), before);
        live.edit_folder(root / "project" / "Content" / "Added", true);
        tajs::project::enrich_manifest(manifest);
        EXPECT_NE(manifest.metadata.at("project_sha256"), before);
    }
    manifest.metadata["project_directory"] = path_text(root / "missing");
    tajs::project::enrich_manifest(manifest);
    require(!manifest.metadata.contains("project_sha256") && !manifest.workload.contains("scene_content_sha256"),
            "Failed hashing must not preserve a stale exact identity");
    manifest.metadata["project_directory"] = path_text(root / "project");
    tajs::project::enrich_manifest(manifest);
    manifest.metadata.erase("project_directory");
    manifest.metadata["shader_directory"].clear();
    manifest.metadata.erase("executable_path");
    tajs::project::enrich_manifest(manifest);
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
    auto const bundle = platform::diagnostics::write_failure_bundle(root / "failure", error);
    EXPECT_EQ(bundle.session_file, root / "failure" / "session.json");
    EXPECT_TRUE(bundle.scene_context.empty());
    bool rejected = false;
    try {
        static_cast<void>(diagnostics::read_session(root / "failure"));
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "Incomplete failure sessions must not be accepted as complete captures");
    auto failed = diagnostics::read_session(root / "failure", 128ULL * 1024 * 1024, true);
    require(!failed.complete && failed.truncated && failed.trigger == failed.end && failed.events.size() == 16 && failed.dropped_events > 0,
            "Explicit failure inspection must retain honest bounds and completeness");
    require(failed.manifest.metadata.at("failure_text_truncated") == "true", "Long UTF-8 failure text must report truncation");
    require(failed.statistics_begin.events_published == failed.statistics_end.events_published &&
                failed.statistics_begin.events_overwritten == failed.statistics_end.events_overwritten,
            "Failure snapshot statistics are point-in-time endpoints, not lifetime-as-interval deltas");
    std::filesystem::remove_all(root);
    std::cout << "Native diagnostics platform contracts passed; no GPU device created.\n";
}

TEST(DiagnosticsPlatform, DeviceRemovalRetainsMatchingSceneSamples) {
    if (tajs::test::execute_in_fresh_process()) {
        return;
    }
    using namespace tajs;
    using namespace tajs::diagnostics;
    test::TestDirectory                temp;
    auto const                         destination = std::filesystem::path(temp.path()) / L"raport-\u0142";
    graphics::DeviceRemovedError const error(DXGI_ERROR_DEVICE_HUNG, "Check graphics fence",
                                             "\nDRED breadcrumb data unavailable (HRESULT 0x887A0004).");
    EXPECT_EQ(error.reason(), DXGI_ERROR_DEVICE_HUNG);
    EXPECT_NE(error.summary().find("DXGI_ERROR_DEVICE_HUNG (HRESULT 0x887A0006)"), std::string_view::npos);
    EXPECT_EQ(error.summary().find("0x887A0004"), std::string_view::npos);
    EXPECT_NE(std::string_view(error.what()).find("0x887A0004"), std::string_view::npos);
    graphics::DeviceRemovedError const other(E_FAIL, "Begin graphics commands");
    EXPECT_NE(other.summary().find("0x80004005"), std::string_view::npos);
    EXPECT_EQ(other.summary().find("HUNG"), std::string_view::npos);

    recorder().configure(Settings{});
    FrameSummary frame{.id = 41,
                       .view_id = 1,
                       .renderer_id = 8,
                       .begin = now(),
                       .kind = FrameKind::Scene,
                       .gpu_status = Status::Valid,
                       .gpu_elapsed_ms = 3511.207,
                       .width = 1180,
                       .height = 604,
                       .sample_begin = 1,
                       .sample_end = 2};
    std::ranges::copy(std::string_view("Scene.optical_media.instrumented"), frame.label.begin());
    ASSERT_TRUE(record(frame));
    frame.id = 42;
    frame.view_id = 2;
    ASSERT_TRUE(record(frame));
    frame.id = 43;
    frame.view_id = 1;
    frame.sample_begin = 2;
    frame.gpu_elapsed_ms = 6.33;
    ASSERT_TRUE(record(frame));
    frame.id = 44;
    frame.sample_end = 3;
    frame.status = frame.gpu_status = Status::Error;
    frame.gpu_elapsed_ms = 0;
    ASSERT_TRUE(record(frame));
    frame.id = 45;
    frame.kind = FrameKind::Present;
    ASSERT_TRUE(record(frame));

    auto const bundle = platform::diagnostics::write_failure_bundle(destination, error.what(), true);
    ASSERT_EQ(bundle.session_file, destination / "session.json");
    EXPECT_EQ(bundle.scene_context,
              "Last scene error: frame 44 | 1180x604 | Scene.optical_media.instrumented | samples [2, 3)\n"
              "Previous valid scene: frame 41 | 1180x604 | Scene.optical_media.instrumented | samples [1, 2) | GPU 3511.21 ms");
    auto const saved = read_session(bundle.session_file, 128ULL * 1024 * 1024, true);
    EXPECT_EQ(saved.manifest.metadata.at("recent_scene_error"), bundle.scene_context);
    EXPECT_EQ(saved.manifest.metadata.at("failure"), error.what());

    // An occupied destination cannot be reported as a successful new export.
    auto const rejected = platform::diagnostics::write_failure_bundle(destination, error.what(), true);
    EXPECT_TRUE(rejected.session_file.empty());
    EXPECT_EQ(rejected.scene_context, bundle.scene_context);

    frame.kind = FrameKind::Scene;
    frame.id = 46;
    frame.sample_end = frame.sample_begin;
    frame.gpu_elapsed_ms = 166.75;
    frame.status = frame.gpu_status = Status::Valid;
    auto phase = make_event(EventKind::Counter, Category::Render, "Path.PhasePixelSamples");
    phase.frame_id = frame.id;
    phase.payload = {2, 25, 0, 0};
    phase.value = 28556;
    ASSERT_TRUE(record(phase));
    ASSERT_TRUE(record(frame));
    // A redraw with no ray queries is not the previous path submission.
    frame.id = 47;
    frame.gpu_elapsed_ms = 4;
    ASSERT_TRUE(record(frame));
    frame.id = 48;
    frame.status = frame.gpu_status = Status::Error;
    phase = make_event(EventKind::Counter, Category::Render, "Path.PhasePixelSamples");
    phase.frame_id = frame.id;
    phase.status = Status::Error;
    phase.payload = {3, 25, 0, 0};
    phase.value = 28556;
    ASSERT_TRUE(record(phase));
    ASSERT_TRUE(record(frame));
    auto const partial = platform::diagnostics::write_failure_bundle(destination.parent_path() / "partial", error.what(), true);
    EXPECT_EQ(
        partial.scene_context,
        "Last scene error: frame 48 | 1180x604 | Scene.optical_media.instrumented | phase 4/25 (28556 pixel samples)\n"
        "Previous valid scene: frame 46 | 1180x604 | Scene.optical_media.instrumented | phase 3/25 (28556 pixel samples) | GPU 166.75 ms");
}
