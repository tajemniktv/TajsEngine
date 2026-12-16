#pragma once

#include "editor/diagnostics/shader_stats.h"
#include "editor/diagnostics/viewport_profile.h"
#include "engine/core/diagnostics/session.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/vendor_telemetry.h"
#include "engine/platform/diagnostics/process_metrics.h"
#include "engine/platform/system_utilization.h"
#include "engine/renderer/diagnostics/completed_frame.h"
#include "engine/scene/render_settings.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tajs::editor {
enum class DiagnosticsPage { Overview, Timeline, Cpu, Gpu, Presentation, Startup, Memory, Shaders, Messages, Captures, Device, Hardware };
enum class DiagnosticsAction { Record, Stop, Export, ExportStartup, NextFrame, ArmSpike, RefreshCaptures, Compare, OpenCaptureFolder };

struct DiagnosticsCapture {
    std::filesystem::path directory;
    std::string           name;
    bool                  incomplete = false;
};

class ViewportGpa;
struct DiagnosticsView {
    unsigned                     timeline_zoom = 1, timeline_window = 0;
    ShaderStatsCache             shader_stats;
    std::shared_ptr<ViewportGpa> gpa;
    ViewportProfile              profile;
    std::set<std::string>        collapsed_groups;
    DiagnosticsPage              page = DiagnosticsPage::Overview;
    float                        scroll_y = 0;
    bool                         follow_viewport = false;
    std::uint64_t                viewport_id = 0;
    void follow_scene(std::uint64_t id) {
        viewport_id = id;
        if (follow_viewport && !frozen && view_filter != id) {
            view_filter = id;
            selected_render.reset();
            ++revision;
        }
    }
    bool                                         frozen = false;
    bool                                         armed_spike = false;
    bool                                         next_frame = false;
    std::optional<std::uint64_t>                 host_filter;
    std::optional<std::uint64_t>                 view_filter;
    std::shared_ptr<diagnostics::Snapshot const> live;
    std::shared_ptr<diagnostics::Snapshot const> frozen_snapshot;
    using RenderHistory = std::deque<std::shared_ptr<renderer::CompletedRenderFrame const>>;
    RenderHistory                                         render_frames;
    RenderHistory                                         frozen_frames;
    std::shared_ptr<renderer::CompletedRenderFrame const> selected_render;
    diagnostics::SessionProgress                          session;
    scene::DiagnosticsSettings                            settings;
    platform::ProcessMetrics                              process;
    std::optional<diagnostics::RecorderStorage>           recorder_storage;
    platform::SystemLoad                                  system;
    graphics::VendorTelemetrySnapshot                     vendor;
    std::optional<graphics::GpuMemorySnapshot>            gpu_memory;
    graphics::UploadStagingStats                          upload;
    graphics::DeviceCapabilities                          caps;
    std::vector<std::pair<std::string, std::string>>      device;
    std::vector<DiagnosticsCapture>                       captures;
    std::optional<std::size_t>                            compare_before;
    std::optional<std::size_t>                            compare_after;
    std::shared_ptr<diagnostics::SessionComparison const> comparison;
    std::function<void(DiagnosticsAction)>                command;
    std::string                                           message;
    bool                                                  worker_busy = false;
    bool                                                  captures_available = false;
    std::uint64_t                                         revision = 0;

    [[nodiscard]] diagnostics::Snapshot const* snapshot() const { return (frozen ? frozen_snapshot : live).get(); }
    [[nodiscard]] bool matches_document_frame(renderer::RenderDiagnosticContext const& context) const {
        // View zero identifies background thumbnails in the editor. They remain
        // in raw history, but must not select or trigger a document capture.
        return context.view_id != 0 && (!host_filter || context.host_id == *host_filter) &&
               (!view_filter || context.view_id == *view_filter);
    }
    [[nodiscard]] RenderHistory const& history() const { return frozen ? frozen_frames : render_frames; }
    [[nodiscard]] std::shared_ptr<renderer::CompletedRenderFrame const> latest_document_frame() const {
        return latest_matching(render_frames);
    }
    [[nodiscard]] std::shared_ptr<renderer::CompletedRenderFrame const> latest_matching(RenderHistory const& frames) const {
        for (auto entry = frames.rbegin(); entry != frames.rend(); ++entry) {
            if (matches_document_frame((*entry)->context)) {
                return *entry;
            }
        }
        return {};
    }
    [[nodiscard]] std::shared_ptr<renderer::CompletedRenderFrame const> selected_frame() const;
    void freeze(bool value);
};

// The editor thread owns this controller. Producer callbacks only write to the
// engine recorder. Snapshot copies and disk work stay outside render recording.
class EditorDiagnostics {
public:
    explicit EditorDiagnostics(graphics::Device& device, std::filesystem::path capture_root, std::filesystem::path shaders);
    ~EditorDiagnostics();
    [[nodiscard]] std::shared_ptr<DiagnosticsView> const& view() const { return view_; }
    void configure(scene::ProjectRenderSettings const& settings, std::filesystem::path project, std::uint64_t generation, bool unsaved);
    void consume(std::shared_ptr<renderer::CompletedRenderFrame const> frame);
    void register_view(std::uint64_t view, std::string source);
    bool poll(platform::SystemLoad system, bool visible);
    void action(DiagnosticsAction action);
    [[nodiscard]] renderer::RenderDiagnosticContext context(std::uint64_t host, std::uint64_t view, std::uint64_t update) const;
    [[nodiscard]] std::uint64_t settings_revision() const { return settings_revision_; }
    [[nodiscard]] diagnostics::CaptureManifest manifest() const;

private:
    struct WorkerResult {
        std::vector<DiagnosticsCapture>                       captures;
        std::shared_ptr<diagnostics::SessionComparison const> comparison;
        std::string                                           message;
    };
    std::filesystem::path next_directory(std::string_view kind) const;
    void start_capture(bool triggered, bool next_frame);
    void export_history(bool startup);
    void refresh_captures();
    void configure_telemetry(scene::DiagnosticsSettings const& requested);
    void sample_telemetry();
    void check_spikes(diagnostics::Snapshot const& snapshot);

    graphics::Device&                        device_;
    std::filesystem::path                    root_;
    std::filesystem::path                    project_;
    std::filesystem::path                    shaders_;
    scene::ProjectRenderSettings             project_settings_;
    std::uint64_t                            generation_ = 0;
    std::uint64_t                            settings_revision_ = 0;
    std::map<std::uint64_t, std::string>     view_sources_;
    std::shared_ptr<DiagnosticsView>         view_ = std::make_shared<DiagnosticsView>();
    std::unique_ptr<graphics::AdlxTelemetry> adlx_;
    platform::ProcessMetricsSampler          process_;
    std::future<WorkerResult>                worker_;
    diagnostics::Tick                        next_poll_ = 0;
    diagnostics::Tick                        next_telemetry_ = 0;
    diagnostics::Id                          session_seen_ = 0;
    std::uint64_t                            spike_frame_sequence_ = 0;
    std::uint64_t                            last_vendor_qpc_ = 0;
    bool                                     configured_ = false;
    bool                                     unsaved_ = true;
};

void apply_diagnostics_policy(scene::DiagnosticsSettings const& settings);
// Worker-only finalizer: snapshots are immutable and remain valid after the renderer closes.
void finalize_render_manifest(diagnostics::CaptureManifest& manifest, diagnostics::CaptureWindow const& window,
                              std::map<std::uint64_t, std::string> const& view_sources = {});
} // namespace tajs::editor
