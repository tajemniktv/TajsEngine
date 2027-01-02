#include "engine/core/tasks.h"
#include "application/commands.h"
#include "tools/capture/experiment.h"
#include "editor/editor.h"
#ifdef TAJS_WITH_NATIVE_TESTS
#include "tests/support/editor_recovery.h"
#include "tests/support/editor_viewports.h"
#endif
#include "editor/geometry_lab.h"
#include "engine/scene/world_cells.h"

#include "editor/editor_windows.h"
#include "editor/diagnostics/diagnostics.h"
#include "editor/diagnostics/viewport_gpa.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "editor/editor_action_queue.h"
#include "editor/editor_project.h"
#include "editor/content_browser.h"
#include "editor/asset_thumbnails.h"
#include "editor/asset_document_preview.h"
#include "editor/asset_import.h"
#include "editor/document_views.h"
#include "editor/scene_viewport.h"
#include "editor/viewport_camera.h"
#include "editor/navigation_job.h"
#include "editor/level_transform.h"
#include "editor/editor_commands.h"
#include "editor/editor_shortcuts.h"
#include "editor/render_preferences.h"
#include "editor/recent_projects.h"
#include "editor/scene_tools.h"
#include "editor/transform_gizmo.h"
#include "editor/ui_script.h"
#include "editor/workspace.h"
#include "engine/assets/gltf.h"
#include "engine/project/content_files.h"
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/png.h"
#include "engine/platform/system_utilization.h"
#include "engine/platform/window.h"
#include "engine/platform/native_prompt.h"
#include "engine/platform/subprocess.h"
#include "engine/platform/window_worker.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/memory/residency.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/capture_refinement.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/runtime/play_preview.h"
#include "engine/scene/authoring.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/material_variants.h"
#include "engine/scene/procedural_authoring.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/components.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/navigation.h"
#include "engine/physics/physics_world.h"
#include "engine/project/native_project.h"
#include "engine/project/project_authoring.h"
#include "engine/core/units.h"
#include "engine/ui/d3d12_compositor.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace tajs::editor {
namespace {
using namespace renderer;
using namespace DirectX;
using platform::PointerPhase;
using scene::Bounds;
using scene::Camera;
using scene::SceneDocument;

using scene::DocumentKey;
using scene::DocumentKind;

// Keep frequent workspace sync and tooltip layout bounded even for a
// many-asset import. The history browser requests the full list on demand.
constexpr std::size_t history_hint_documents = 8;

struct Selection {
    scene::EntityId id = 0;
};

class UpdateMeasurement {
public:
    UpdateMeasurement(std::uint64_t id, std::uint64_t generation) {
        frame_.id = id;
        frame_.update_id = id;
        frame_.project_generation = generation;
        frame_.kind = diagnostics::FrameKind::Editor;
        frame_.begin = diagnostics::now();
    }
    ~UpdateMeasurement() { finish(); }
    UpdateMeasurement(UpdateMeasurement const&) = delete;
    UpdateMeasurement& operator=(UpdateMeasurement const&) = delete;
    UpdateMeasurement(UpdateMeasurement&&) = delete;
    UpdateMeasurement& operator=(UpdateMeasurement&&) = delete;
    void finish() noexcept {
        if (finished_)
            return;
        frame_.end = diagnostics::now();
        frame_.cpu_elapsed_ms = diagnostics::milliseconds(frame_.begin, frame_.end);
        static_cast<void>(diagnostics::record(frame_));
        diagnostics::frame_mark("Editor update");
        finished_ = true;
    }

private:
    diagnostics::FrameSummary frame_;
    bool                      finished_ = false;
};

std::filesystem::path diagnostics_capture_root() {
    try {
        return editor_preferences_path().parent_path() / L"captures";
    } catch (std::exception const& error) {
        core::log_format(core::LogLevel::Warning, "diagnostics", "Capture storage is unavailable: {}", error.what());
        return {};
    }
}

graphics::Device& compositor_device(graphics::Device& device, StartupProgress const& startup) {
    if (startup) {
        startup(StartupStage::EditorGraphics);
    }
    return device;
}

// One device lifetime. No authoring state or HWND belongs to this group.
struct EditorGraphics {
    EditorGraphics(std::filesystem::path const& assets, bool validation, bool scripted, StartupProgress const& startup)
        : device(validation), utilization(device.native().GetAdapterLuid()),
          resources(std::make_shared<RenderResources>(device, scripted ? nullptr : std::make_shared<FramePipelineWorker>())),
          compositor(compositor_device(device, startup), assets), thumbnails(assets, resources),
          diagnostics(device, diagnostics_capture_root(), assets) {
        diagnostics.view()->gpa = gpa;
    }
    ~EditorGraphics() { gpa->close(); }

    // GPA initializes before the queues and closes after the recording drain.
    std::shared_ptr<ViewportGpa>     gpa = std::make_shared<ViewportGpa>();
    graphics::Device                 device;
    platform::SystemUtilization      utilization;
    std::shared_ptr<RenderResources> resources;
    ui::D3D12Compositor              compositor;
    AssetThumbnails                  thumbnails;
    EditorDiagnostics                diagnostics;
};

enum class EditorMode { Interactive, Scripted, Transient };

class Editor {
public:
#ifdef TAJS_WITH_NATIVE_TESTS
    test::RecoveryProbe*       recovery_probe_ = nullptr;
    test::ViewportProbe const* viewport_probe_ = nullptr;
#endif
    Editor(std::filesystem::path const& assets, std::filesystem::path const& scene, bool const validation, bool const ambient_occlusion,
           EditorMode mode, std::function<void()> launch_gallery, StartupProgress const& startup)
        : shader_assets_(assets), validation_(validation), mode_(mode),
          gpu_(std::make_unique<EditorGraphics>(assets, validation, mode == EditorMode::Scripted, startup)), windows_(gpu_->device),
          no_ao_override_(!ambient_occlusion), remember_projects_(mode == EditorMode::Interactive),
          launch_gallery_(std::move(launch_gallery)) {
        TAJS_PROFILE_SCOPE_CATEGORY("Editor initialization", diagnostics::Category::Startup);
        if (startup) {
            startup(StartupStage::OpeningProject);
        }
        bind_host(main_window());
        std::wstring preference_issue;
        try {
            if (mode_ != EditorMode::Transient) {
                preferences_path_ = editor_preferences_path();
                preferences_ = load_or_migrate_editor_preferences();
            }
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not read editor preferences: {}", error.what());
            preference_issue = L"Using default editor settings. " + wide(error.what());
        }
        gpu_->device.set_streaming_allocation_limit(preferences_.streaming_allocation_limit_bytes());
        gpu_->device.set_residency_policy(preferences_.residency_policy());
        main_window().workspace.restore_layout(preferences_.workspace);
        if (scene.empty() || assets::is_model_source(scene)) {
            auto       document = scene.empty() ? SceneDocument{} : tajs::scene::create_default_scene();
            auto const id = project_.session().add_scene(std::move(document), "Untitled", {}, {}, true);
            open_document({DocumentKind::Scene, id});
        }
        if (!scene.empty()) {
            open(scene);
        }
        if (!preference_issue.empty()) {
            main_window().workspace.set_status(std::move(preference_issue));
        }
        configure_diagnostics();
        diagnostics::instant("Editor initialized", diagnostics::Category::Startup);
    }

    ~Editor() {
        save_viewport_cameras(camera_store());
        // An accepted journal must finish before process shutdown.
        if (saving_.valid()) {
            saving_.wait();
        }
        closed_ = true;
        try {
            recording_.drain();
            if (gpu_)
                gpu_->device.wait_idle();
        } catch (...) {
            // Device removal can leave the graphics queue unavailable during shutdown.
        }
    }

    void run(std::filesystem::path const& script_path, StartupProgress const& startup) {
        std::optional<UiScript> script;
        if (!script_path.empty()) {
            script.emplace(script_path);
            scripted_experiments_ = std::filesystem::absolute(script_path).parent_path() / "experiments";
            gpu_->compositor.enable_profiling();
        }
        UiScriptState script_state;
        activate_tool_windows_ = remember_projects_;
#ifdef TAJS_WITH_NATIVE_TESTS
        if (viewport_probe_)
            activate_tool_windows_ = true;
#endif
        main_window().window.show(activate_tool_windows_);
        for (std::size_t index = 0; index < preferences_.floating_panels.size(); ++index) {
            if (auto const bounds = preferences_.floating_panels[index]) {
                detach_panel(static_cast<DockPanel>(index), main_document_host, std::nullopt, bounds);
            }
        }
        if (startup) {
            startup(StartupStage::Ready);
        }
        diagnostics::instant("Editor window shown", diagnostics::Category::Startup);
#ifdef TAJS_WITH_NATIVE_TESTS
        if (viewport_probe_)
            open_scene_viewport(views_.active(main_window().host));
#endif
        for (;;) {
            try {
                run_frames(script, script_state);
                return;
            } catch (graphics::DeviceRemovedError const& error) {
                if (closed_ || script)
                    throw;
                if (!recover_graphics(error))
                    return;
            }
        }
    }

private:
    void run_frames(std::optional<UiScript>& script, UiScriptState& script_state) {
        platform::MessageTimer timer;
        auto                   previous_tick = Clock::now();
        auto                   previous_animation = previous_tick;
        Clock::time_point      next_load_update{};
        while (!closed_ && main_window().window.poll()) {
            auto const tick = Clock::now();
            update_id_ = diagnostics::next_id();
            UpdateMeasurement update_measurement(update_id_, project_.generation());
            diagnostics::instant("Editor input poll", diagnostics::Category::Editor);
            bool const playing = poll_play();
            if (!recording_.poll()) {
                raw_delta_seconds_ = std::chrono::duration<double>(tick - previous_tick).count();
                previous_tick = tick;
                auto const elapsed = std::min(.05F, static_cast<float>(raw_delta_seconds_));
                main_window().workspace.poll();
                process_editor_actions();
                if (closed_)
                    break;
                finish_normal_comparison();
                finish_navigation_job();
                update_asset_drag_preview();
                for (auto& tool : windows_.secondary()) {
                    if (tool->closing || !tool->window.presentable())
                        continue;
                    HostScope const scope(context_host_, tool->host);
                    tool->workspace.poll();
                    measure_host(*tool, elapsed);
                }
                measure_host(main_window(), elapsed);
                update_measurement.finish();
                TAJS_PROFILE_WAIT("Editor recording worker wait");
                timer.wait_until(Clock::now() + std::chrono::milliseconds(playing ? 8 : 200), recording_.completion_event());
                continue;
            }
            retained_views_.clear();
            retained_previews_.clear();
            for (auto& [id, preview] : document_previews_)
                preview->accept_recording();
#ifdef TAJS_WITH_NATIVE_TESTS
            if (viewport_probe_) {
                auto const viewport = [&](EditorWindow& window) -> test::SceneViewport {
                    HostScope const scope(context_host_, window.host);
                    return {window, scene_runtime().viewport, scene_view()};
                };
                if (windows_.secondary().empty())
                    throw std::runtime_error("No detached Scene viewport");
                if (!(*viewport_probe_)(gpu_->device, viewport(main_window()), viewport(*windows_.secondary().front())))
                    break;
            }
#endif
            if (main_presented_) {
#ifdef TAJS_WITH_NATIVE_TESTS
                if (recovery_probe_ && main_rendered_) {
                    test::RecoveryProbe::Commands commands;
                    commands.queue_save = [this] { queue_save(std::nullopt); };
                    commands.rename_scene = [this] {
                        edit_level_file({.action = AssetAction::RelocateScene, .asset = active_level_id(), .value = L"Renamed"});
                    };
                    commands.begin_save = [this] { begin_next_save(); };
                    commands.dispatch_detached = [this](Action action) {
                        if (windows_.secondary().empty()) {
                            open_scene_viewport(views_.active(main_window().host));
                        }
                        if (windows_.secondary().empty()) {
                            throw std::runtime_error("No detached Scene viewport");
                        }
                        HostScope const scope(context_host_, windows_.secondary().front()->host);
                        dispatch({.action = action, .view = views_.active(context_host_)});
                    };
                    if (!recovery_probe_->presented(project_.session(), gpu_->device.diagnostics_queue_id(),
                                                    scene_runtime().viewport.diagnostics_id(), commands)) {
                        break;
                    }
                    main_window().dirty = true;
                    refresh_scene_render();
                }
#endif
                ++script_state.presented;
                if (main_rendered_)
                    ++script_state.scene_frames;
                main_presented_ = false;
            }
            configure_diagnostics();
            collect_diagnostics();
            main_window().workspace.poll();
            if (std::exchange(thumbnails_changed_, false)) {
                main_window().workspace.refresh_asset_previews();
                for (auto& tool : windows_.secondary()) {
                    tool->workspace.refresh_asset_previews();
                }
                main_window().dirty = true;
            }
            thumbnail_status_.clear();
            gpu_->thumbnails.publish_status([this](auto id, auto status) { thumbnail_status_.emplace(id, std::move(status)); });
            if (tick >= next_load_update) {
                auto const load = gpu_->utilization.latest();
                main_window().workspace.set_system_load(load);
                for (auto const& tool : windows_.secondary()) {
                    if (!tool->closing) {
                        tool->workspace.set_system_load(load);
                    }
                }
                next_load_update = tick + std::chrono::seconds(1);
            }
            raw_delta_seconds_ = std::chrono::duration<double>(tick - previous_tick).count();
            float const elapsed = std::min(0.05F, static_cast<float>(raw_delta_seconds_));
            previous_tick = tick;
            process_editor_actions();
            finish_normal_comparison();
            finish_navigation_job();
            update_asset_drag_preview();
            configure_diagnostics();
            gpu_->thumbnails.set_database(project_.session().database());
            if (closed_ || (script && script->done())) {
                break;
            }

            poll_import_write();
            start_import_write();
            reclaim_inactive_render_views(tick);

            auto const animation_elapsed = std::min(.05F, std::chrono::duration<float>(tick - previous_animation).count());
            previous_animation = tick;
            auto const input = update_frame_input(elapsed);
            tick_scene_preview(input.extent, animation_elapsed);
            auto* const preview = prepare_asset_document(main_window().workspace, {}, input.extent.dpi);

            main_window().dirty |= preview && preview->wants_frame();
            std::chrono::milliseconds script_delay{};
            if (script && step_script(*script, script_state, tick, script_delay)) {
                // Apply scripted actions through the normal editor event loop before advancing.
                continue;
            }
            tick_capture(tick);
            tick_experiment();
            FrameWake wake;
            if (playing) {
                wake.deadline = tick + std::chrono::milliseconds(8);
            }
            record_secondary_frames(elapsed, animation_elapsed, wake);
            auto focus = foreground_viewport();
            auto work = input.extent.client.cx > 0 && input.extent.client.cy > 0
                            ? scene_runtime().viewport.plan(gpu_->device, input.extent.viewport, input.moving_camera)
                            : ViewportWork{};
            update_pipeline_status(main_window(), work);
            update_measurement.finish();
            auto const frame_start = Clock::now();
            if (main_frame_due(input, work, timer, tick, frame_start, script_delay, focus.view != focused_view_.lock(), wake)) {
                queue_host_frame(main_window(), input.extent, work, preview, frame_start);
            }
            submit_frame_batch(std::move(focus));
        }
        recording_.drain();
        recording_.poll();
        if (closed_) {
            main_window().window.hide();
            for (auto& tool : windows_.secondary())
                tool->window.hide();
        }
        gpu_->device.wait_idle();
        collect_diagnostics();
    }

    platform::MessageTimer::Clock::time_point last_recovery_{};

    void release_graphics() {
        recording_.drain();
        // A worker error can coincide with loss observed by the UI thread.
        // Consume its exception before reusing the worker for another device.
        try {
            recording_.poll();
        } catch (std::exception const& error) {
            core::log(core::LogLevel::Warning, "editor", error.what());
        }
        batch_.clear();
        retained_views_.clear();
        retained_previews_.clear();
        focused_view_.reset();
        viewport_capture_.reset();
        document_previews_.clear();
        thumbnail_status_.clear();
        thumbnails_changed_ = main_presented_ = main_rendered_ = false;
        last_scene_availability_.reset();
        for (auto& [id, runtime] : scene_runtimes_) {
            runtime.completed_frame.reset();
            runtime.viewport.release_graphics();
        }
        empty_scene_runtime_.viewport.release_graphics();
        main_window().release_graphics();
        for (auto& host : windows_.secondary())
            host->release_graphics();
        gpu_.reset();
        // Consume the old queue's final diagnostics without handing them to
        // the next generation's view models.
        for (auto const& completed : renderer::completed_diagnostics_history(completion_cursor_))
            completion_cursor_ = std::max(completion_cursor_, completed->completion_sequence);
    }

    bool recover_graphics(graphics::DeviceRemovedError const& error) {
        core::log(core::LogLevel::Error, "editor", error.what());
        bool const interrupted = static_cast<bool>(viewport_capture_);
        auto const started = Clock::now();
        auto const deadline = started + std::chrono::seconds(10);
        release_graphics();
        try {
            // One automatic attempt per incident. A replacement that immediately
            // fails again must not trap the author in an endless restart loop.
            if (last_recovery_ != Clock::time_point{} && started - last_recovery_ < std::chrono::seconds(30))
                throw std::runtime_error("The replacement graphics device also stopped working.");
            last_recovery_ = started;
            auto check_deadline = [&] {
                if (Clock::now() >= deadline)
                    throw std::runtime_error("The graphics recovery deadline expired.");
            };
            check_deadline();
#ifdef TAJS_WITH_NATIVE_TESTS
            if (recovery_probe_)
                recovery_probe_->before_recreate();
#endif
            gpu_ = std::make_unique<EditorGraphics>(shader_assets_, validation_, mode_ == EditorMode::Scripted, StartupProgress{});
            gpu_->device.set_streaming_allocation_limit(preferences_.streaming_allocation_limit_bytes());
            gpu_->device.set_residency_policy(preferences_.residency_policy());
            check_deadline();
            main_window().surface = gpu_->device.create_presentation_surface(main_window().window.handle());
            configure_diagnostics();
            main_window().workspace.bind_diagnostics(gpu_->diagnostics.view());
            for (auto& host : windows_.secondary())
                host->workspace.bind_diagnostics(gpu_->diagnostics.view());
            gpu_->thumbnails.set_database(project_.session().database());
            sync_view();
            check_deadline();
            main_window().workspace.set_status(interrupted ? L"Graphics restored. PNG export interrupted." : L"Graphics restored.");
            return true;
        } catch (std::exception const& failure) {
            core::log(core::LogLevel::Error, "editor", failure.what());
            if (gpu_)
                release_graphics();
            save_without_graphics(wide(failure.what()));
            return false;
        }
    }

    void retain_recording_views() {
        // A close, replacement or project edit may detach a view while
        // recording. Retire its resources only at the next idle boundary.
        for (auto const& [id, level] : scene_runtimes_)
            if (auto view = level.viewport.render_view())
                retained_views_.push_back(view);
        for (auto const& [id, asset] : document_previews_)
            retained_previews_.push_back(asset);
    }

    struct ViewportFocus {
        HWND                                       window = nullptr;
        std::shared_ptr<SceneViewport::RenderView> view;
    };

    ViewportFocus foreground_viewport() {
        auto const foreground = platform::Window::presentable_foreground();
        if (!foreground || actions_.transition())
            return {};
        auto viewport = [&](EditorWindow& host) -> ViewportFocus {
            if (host.window.handle() != foreground || host.closing || !host.window.presentable() || host.workspace.viewport_rect().empty())
                return {};
            auto const level = scene_runtimes_.find(views_.active(host.host));
            if (level == scene_runtimes_.end())
                return {};
            return {foreground, level->second.viewport.render_view()};
        };
        if (main_window().window.handle() == foreground)
            return viewport(main_window());
        for (auto& host : windows_.secondary()) {
            if (host->window.handle() == foreground)
                return viewport(*host);
        }
        return {};
    }

    void apply_viewport_focus(ViewportFocus focus) {
        // Native focus can move after the UI thread has queued a batch.
        if (focus.view && platform::Window::presentable_foreground() != focus.window)
            focus.view.reset();
        auto const previous = focused_view_.lock();
        if (previous == focus.view)
            return;
        auto const waiting = graphics::pending_residency_demand(gpu_->device.native());
        auto       set_focused = [&](SceneViewport::RenderView& view, bool focused) {
            view.focused = focused;
            if (!view.renderer) {
                return;
            }
            view.renderer->set_viewport_focused(focused);
            // Focus changes admission priority. A settled image needs no
            // new scene recording unless detail can be released or restored.
            auto const& geometry = view.renderer->mesh_lods();
            auto const& pages = geometry.paging;
            auto const& mips = view.renderer->material_mips();
            auto const  contested = [&](graphics::MemorySubsystem group) {
                return waiting.device.any() || waiting.subsystem[static_cast<std::size_t>(group)];
            };
            if (((pages.pages || geometry.replacement_bytes) && contested(graphics::MemorySubsystem::MeshPages)) ||
                (mips.streamed && contested(graphics::MemorySubsystem::Materials)) ||
                pages.fallback == renderer::MeshPageFallback::ResidencyPriority || mips.pressure_reduced) {
                view.retry_frame = true;
            }
        };
        if (previous)
            set_focused(*previous, false);
        if (focus.view)
            set_focused(*focus.view, true);
        focused_view_ = focus.view;
    }

    void submit_frame_batch(ViewportFocus focus) {
        if (batch_.empty() && !gpu_->thumbnails.pending() && focus.view == focused_view_.lock())
            return;
        retain_recording_views();
        // Hosts check readiness before recording starts. The first one can
        // consume the only free command slot, so rotate priority on contention.
        if (batch_.size() > 1) {
            auto const first = batch_cursor_++ % batch_.size();
            std::rotate(batch_.begin(), batch_.begin() + static_cast<std::ptrdiff_t>(first), batch_.end());
        }
        recording_.submit([this, focus = std::move(focus), frames = std::exchange(batch_, {})] {
            if (closed_)
                return;
            apply_viewport_focus(focus);
#ifdef TAJS_WITH_NATIVE_TESTS
            if (recovery_probe_ && main_rendered_ && recovery_probe_->inject)
                std::exchange(recovery_probe_->inject, {})(gpu_->device);
#endif
            thumbnails_changed_ = gpu_->thumbnails.prepare(gpu_->device);
            for (auto const& frame : frames) {
                if (closed_)
                    break;
                frame();
            }
        });
    }

    struct FileImport {
        HostId        host;
        ImportRequest request;
    };

    struct ImportBatch {
        std::uint64_t generation;
        ImportRequest request;
        std::size_t   total;
        std::size_t   current = 0;
        std::size_t   failed = 0;
        std::wstring  first_error{};
        std::wstring  save_error{};
    };

    using Clock = platform::MessageTimer::Clock;

    struct ViewportCapture {
        std::filesystem::path                     path;
        std::shared_ptr<Renderer>                 renderer;
        CaptureRefinement                         refinement;
        Camera                                    camera;
        SIZE                                      extent;
        HostId                                    host;
        Clock::time_point                         last_progress;
        std::uint64_t                             submission = 0;
        bool                                      refined = false;
        std::optional<graphics::TextureReadback>  readback{};
        std::exception_ptr                        error{};
        std::optional<scene::RenderWorldSnapshot> world{};
    };

    struct FrameInput {
        WindowExtent extent;
        bool         moving_camera;
    };

    EditorWindow& main_window() { return windows_.main(); }
    EditorWindow const& main_window() const { return windows_.main(); }

    struct HostScope {
        HostId& current;
        HostId  previous;
        HostScope(HostId& value, HostId host) : current(value), previous(std::exchange(value, host)) {}
        ~HostScope() { current = previous; }
    };

    struct TerrainTarget {
        assets::AssetId                              asset;
        scene::EntityId                              entity;
        std::shared_ptr<assets::TerrainSource const> source;
        XMFLOAT4X4                                   transform;
    };

    struct TerrainGesture {
        TerrainTarget                                target;
        assets::TerrainBrush                         brush;
        std::vector<assets::TerrainStrokePoint>      points{};
        std::vector<std::size_t>                     breaks{};
        std::shared_ptr<assets::TerrainSource const> preview{};
        bool                                         gap = false;
        bool                                         pending = false;
        assets::AssetId                              foliage_mesh{};
        float                                        foliage_spacing_m = 0.F;
    };

    struct TerrainCursor {
        TerrainTarget target;
        XMFLOAT2      position;
        bool          includes_cutouts;
    };

    struct TerrainFillMesh {
        std::shared_ptr<assets::TerrainSource const> source;
        std::shared_ptr<assets::MeshAsset const>     mesh;
    };

    struct NavigationOverlay {
        std::shared_ptr<SceneDocument const>         document;
        std::shared_ptr<scene::NavigationMesh const> preview_mesh{};
        scene::AssetCatalog                          catalog;
        std::vector<XMFLOAT3>                        samples{};
        std::vector<std::array<XMFLOAT3, 2>>         edges{};
        std::wstring                                 status{};
        bool                                         preview = false;
    };

    struct SceneRuntime {
        struct Orbit {
            ui::Point last;
            XMFLOAT3  pivot;
        };
        std::optional<Orbit>                                  orbit;
        SceneViewport                                         viewport;
        std::uint64_t                                         cadence_epoch = 0;
        LevelTransformGesture                                 gesture;
        bool                                                  staged_transform = false;
        std::optional<XMFLOAT4X4>                             selection_world;
        std::vector<OverlayTriangle>                          overlay;
        std::optional<TerrainGesture>                         terrain_gesture;
        std::optional<TerrainCursor>                          terrain_cursor;
        std::uint64_t                                         terrain_preview_revision = 0;
        std::unordered_map<scene::EntityId, TerrainFillMesh>  terrain_fill_meshes;
        std::shared_ptr<renderer::CompletedRenderFrame const> completed_frame;
        std::unique_ptr<physics::PhysicsWorld>                walking;
        NavigationOverlay                                     navigation;
        physics::CharacterId                                  walking_character = 0;
        float                                                 walking_accumulator = 0.F;
        float                                                 walking_eye_height = 1.62F;
    };

    struct GraphProjection {
        scene::AssetCatalog                  catalog;
        std::shared_ptr<SceneDocument const> level;
        scene::EntityWorld const*            source = nullptr;
        scene::ResolvedSceneGraph            resolved;
        SceneDocument                        document;
        std::optional<SourceEditContext>     source_edit;
    };

    struct AssetDragScene {
        AssetEvent                                edit;
        scene::AssetCatalog                       catalog;
        std::shared_ptr<SceneDocument const>      level;
        std::optional<scene::RenderWorldSnapshot> world{};
        std::uint64_t                             revision = 0;
    };

    scene::EntityWorld const* authored_graph(DocumentView const& view) const {
        if (view.document.kind == DocumentKind::Scene) {
            auto const* level = project_.session().find_scene(view.document.id);
            return level && level->document ? level->document.get() : nullptr;
        }
        return nullptr;
    }

    static scene::EntityWorld mounted_source(scene::EntityWorld mounted, scene::EntityId instance) {
        auto placement = mounted.record(instance);
        placement.composition->overrides.clear();
        std::erase_if(mounted.bindings,
                      [&](auto const& binding) { return binding.owner.entity == instance && !binding.owner.path.empty(); });
        mounted.replace(std::move(placement));
        return mounted;
    }

    GraphProjection const& graph_projection(DocumentView const& view) const {
        auto const* source = authored_graph(view);
        if (!source) {
            throw std::invalid_argument("Open a Scene for this command.");
        }
        auto const  catalog = project_.session().database();
        auto const* level = view.document.kind == DocumentKind::Scene ? project_.session().find_scene(view.document.id) : nullptr;
        auto        source_edit = view.scene_state->source_edit;
        if (source_edit) {
            auto const* link = source->try_get<scene::LinkedSceneInstance>(source_edit->placement);
            if (!link || link->source != source_edit->source || !catalog->find(source_edit->source)) {
                view.scene_state->source_edit.reset();
                source_edit.reset();
            }
        }
        auto& cached = graph_projections_[view.id];
        if (cached.catalog != catalog || cached.source != source || cached.level != (level ? level->document : nullptr) ||
            cached.source_edit != source_edit) {
            GraphProjection next;
            next.catalog = catalog;
            next.level = level ? level->document : nullptr;
            next.source = source;
            next.source_edit = source_edit;
            if (source_edit) {
                auto mounted = mounted_source(*source, source_edit->placement);
                next.resolved = scene::resolve_scene_instances(mounted, *catalog);
            } else {
                next.resolved = scene::resolve_scene_instances(*source, *catalog);
            }
            if (next.level) {
                next.document = *next.level;
            }
            static_cast<scene::EntityWorld&>(next.document) = next.resolved.graph;
            next.document.foliage.insert(next.document.foliage.end(), next.resolved.foliage.begin(), next.resolved.foliage.end());
            if (source_edit) {
                auto const& source_scene = catalog->find(source_edit->source)->get<assets::SceneAsset>()->graph;
                auto const  resolved_source = scene::resolve_scene_instances(source_scene, *catalog);
                auto const  mounted_entity = [&](scene::EntityId id) -> scene::EntityId {
                    if (!id) {
                        return 0U;
                    }
                    auto const* origin = scene::scene_origin(resolved_source, id);
                    auto const  found = std::ranges::find_if(next.resolved.origins, [&](scene::SceneEntityOrigin const& candidate) {
                        if (candidate.instance != source_edit->placement || candidate.path.empty() ||
                            candidate.path.front() != scene::SceneEntityKey{source_edit->source, origin ? origin->instance : id}) {
                            return false;
                        }
                        return origin ? std::ranges::equal(std::span(candidate.path).subspan(1), origin->path) : candidate.path.size() == 1;
                    });
                    return found == next.resolved.origins.end() ? 0U : found->entity;
                };
                next.document.active_camera = mounted_entity(source_scene.active_camera);
                next.document.active_environment = mounted_entity(source_scene.active_environment);
            }
            // Only the resolved Scene can retire a selection. View-local filters and visibility never do.
            view.scene_state->document->reconcile(next.resolved.graph);
            cached = std::move(next);
        }
        return cached;
    }

    std::optional<DocumentKey> source_edit_target(DocumentView const* view) const {
        if (!view || !view->scene_state || !view->scene_state->source_edit) {
            return std::nullopt;
        }
        auto const& projection = graph_projection(*view);
        if (!projection.source_edit) {
            return std::nullopt;
        }
        auto const id = projection.source_edit->source;
        return DocumentKey{DocumentKind::Scene, id};
    }

    std::optional<DocumentKey> edit_target(DocumentView const* view) const {
        if (!view || !document_exists(view->document)) {
            return std::nullopt;
        }
        if (view->scene_state && view->scene_state->source_edit) {
            return source_edit_target(view);
        }
        return view->document;
    }

    std::optional<SceneDocument> source_context_draft(DocumentView const& view, SceneDocument const& edited) const {
        auto const& projection = graph_projection(view);
        auto const& context = projection.source_edit.value();
        auto const& catalog = *project_.session().database();
        auto        source = catalog.find(context.source)->get<assets::SceneAsset>()->graph;
        if (scene::store_source_context_edits(source, projection.resolved, projection.document, edited, context.placement, catalog)) {
            return source;
        }
        return std::nullopt;
    }

    void publish_source_edit(assets::AssetId id, SceneDocument source, assets::AssetDatabase catalog) {
        catalog.replace(id, assets::SceneAsset{std::move(source)});
        scene::SessionEdit publication;
        publication.label = "Edit linked source · " + catalog.find(id)->name;
        publication.database = std::make_shared<assets::AssetDatabase const>(std::move(catalog));
        auto const changed = project_.session().commit(std::move(publication));
        publish_asset_changes(changed, {});
    }

    scene::EntityId local_source_entity(GraphProjection const& projection, scene::EntityId entity) const {
        auto const* origin = scene::scene_origin(projection.resolved, entity);
        if (!origin || origin->instance != projection.source_edit->placement || origin->path.size() != 1) {
            throw std::invalid_argument("Select a local source entity.");
        }
        return origin->path.front().entity;
    }

    SceneDocument authored_level_edit(SceneDocument const& edited) const {
        auto const* view = views_.find(views_.active(context_host_));
        if (!view || view->document.kind != DocumentKind::Scene) {
            throw std::invalid_argument("Activate a Scene for this command.");
        }
        auto const& projection = graph_projection(*view);
        if (projection.source_edit) {
            throw std::invalid_argument("Exit source editing before editing the containing Scene.");
        }
        auto authored = *projection.level;
        scene::store_scene_edits(authored, projection.resolved, edited);
        return authored;
    }

    SceneRuntime& scene_runtime() {
        auto const found = scene_runtimes_.find(views_.active(context_host_));
        return found == scene_runtimes_.end() ? empty_scene_runtime_ : found->second;
    }

    SceneRuntime const& scene_runtime() const {
        auto const found = scene_runtimes_.find(views_.active(context_host_));
        return found == scene_runtimes_.end() ? empty_scene_runtime_ : found->second;
    }

    void configure_diagnostics() {
        auto const path = native_project() ? native_project()->path() : std::filesystem::path{};
        gpu_->diagnostics.configure(project_.session().settings(), path, project_.generation(), project_.session().dirty());
    }

    void collect_diagnostics() {
        auto&       state = *gpu_->diagnostics.view();
        auto const* current = views_.find(state.viewport_id);
        if (!current || current->document.kind != DocumentKind::Scene || views_.active(current->host) != current->id) {
            ViewId active = 0;
            for (auto const& view : views_.ordered()) {
                if (view.document.kind == DocumentKind::Scene && views_.active(view.host) == view.id) {
                    active = view.id;
                    if (view.host == main_document_host)
                        break;
                }
            }
            state.follow_scene(active);
        } else
            state.follow_scene(current->id);
        gpu_->device.collect_diagnostics();
        bool availability_changed = false;
        for (auto const& completed : renderer::completed_diagnostics_history(completion_cursor_)) {
            completion_cursor_ = std::max(completion_cursor_, completed->completion_sequence);
            gpu_->diagnostics.consume(completed);
            auto const* view = views_.find(completed->context.view_id);
            if (view && view->document.kind == DocumentKind::Scene) {
                auto& runtime = scene_runtimes_.at(view->id);
                if (completed->renderer_id == runtime.viewport.diagnostics_id()) {
                    runtime.completed_frame = completed;
                    view->scene_state->path_inspector.complete(completed);
                    if (last_scene_availability_ != completed->plan.availability) {
                        last_scene_availability_ = completed->plan.availability;
                        availability_changed = true;
                    }
                    if (views_.active(view->host) == view->id) {
                        host_workspace(view->host).set_completed_frame(completed);
                    }
                }
            }
        }
        if (availability_changed) {
            if (auto const key = project_.session().settings_document()) {
                auto const* settings = views_.find(*key);
                if (settings && views_.active(settings->host) == settings->id) {
                    host_workspace(settings->host).set_quality_preview(last_scene_availability_);
                }
            }
        }
        bool const diagnostics_open =
            main_window().workspace.diagnostics_visible() || std::ranges::any_of(windows_.secondary(), [](auto const& host) {
                return !host->closing && host->workspace.diagnostics_visible();
            });
        if (gpu_->diagnostics.poll(gpu_->utilization.latest(), diagnostics_open)) {
            main_window().workspace.refresh_diagnostics();
            for (auto& host : windows_.secondary()) {
                host->workspace.refresh_diagnostics();
            }
        }
    }

    void record_animation(std::span<scene::AnimationPlayback const> playback, float applied) {
        for (auto const& player : playback) {
            auto event =
                diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Scene, "Animation advance",
                                        std::format("raw_delta_s={};applied_delta_s={};player={};time_s={};playing={}", raw_delta_seconds_,
                                                    applied, player.entity, player.time_seconds, player.playing));
            event.frame_id = update_id_;
            event.related_id = views_.active(context_host_);
            event.payload = {context_host_, project_.generation(), player.entity, player.clip};
            event.value = player.time_seconds;
            diagnostics::set_unit(event, "s");
            static_cast<void>(diagnostics::record(event));
        }
    }

    void reclaim_inactive_render_views(Clock::time_point now) {
        TAJS_PROFILE_SCOPE_CATEGORY("Retire inactive views", diagnostics::Category::Editor);
        constexpr auto grace = std::chrono::seconds(5);
        for (auto const& view : views_.ordered()) {
            bool const active = views_.active(view.host) == view.id;
            if (active && host_window(view.host).window.presentable()) {
                inactive_views_.erase(view.id);
                continue;
            }
            if (!inactive_views_.try_emplace(view.id, now).second)
                continue;
            if (auto level = scene_runtimes_.find(view.id); level != scene_runtimes_.end()) {
                ++level->second.cadence_epoch;
                if (auto const& view_state = level->second.viewport.render_view(); view_state && view_state->renderer) {
                    view_state->renderer->withdraw_residency_demand();
                }
            }
        }
        if (inactive_views_.empty())
            return;
        // Withdraw every newly hidden reader before deciding which retained
        // views can help the remaining readers. Tab order must not affect this.
        auto const waiting = graphics::pending_residency_demand(gpu_->device.native());
        auto const helps = [&](graphics::MemorySubsystem group) {
            return waiting.device.any() || waiting.subsystem[static_cast<std::size_t>(group)];
        };
        for (auto const& [id, since] : inactive_views_) {
            bool const expired = now - since >= grace;
            if (!expired && !waiting.any())
                continue;
            if (auto level = scene_runtimes_.find(id); level != scene_runtimes_.end()) {
                auto& runtime = level->second;
                if (auto const& target = runtime.viewport.render_view()) {
                    auto const* renderer = target->renderer.get();
                    bool const  contested =
                        renderer && ((helps(graphics::MemorySubsystem::Materials) && renderer->material_mips().streamed) ||
                                     (helps(graphics::MemorySubsystem::MeshPages) &&
                                      (renderer->mesh_lods().paging.committed_bytes || renderer->mesh_lods().replacement_bytes)));
                    if (expired || contested) {
                        // Keep the document camera and live simulation. Queued
                        // draws retain their own render view through retirement.
                        runtime.completed_frame.reset();
                        runtime.viewport.release_graphics();
                    }
                }
            }
            if (!expired)
                continue;
            if (auto preview = document_previews_.find(id);
                preview != document_previews_.end() && (preview->second->has_render_resources() || preview->second->wants_frame())) {
                preview->second->release_inactive_resources();
            }
        }
    }

    Workspace& context_workspace() { return host_workspace(context_host_); }
    platform::Window& context_window() { return host_window(context_host_).window; }

    AssetDocumentPreview* prepare_asset_document(Workspace& workspace, HostId host, float scale) {
        TAJS_PROFILE_SCOPE_CATEGORY("Prepare asset document", diagnostics::Category::Asset);
        HostScope const scope(context_host_, host);
        auto const*     view = views_.find(views_.active(host));
        if (!view || view->document.kind != DocumentKind::Asset) {
            return nullptr;
        }
        auto const bounds = workspace.asset_document_preview_rect();
        if (bounds.empty()) {
            return nullptr;
        }
        auto& preview = document_previews_[view->id];
        if (!preview) {
            preview = std::make_shared<AssetDocumentPreview>(shader_assets_, gpu_->resources, view->id);
        }
        auto const extent = [scale](float dip) { return static_cast<unsigned>(std::clamp(std::lround(dip * scale), 1L, 2048L)); };
        preview->prepare(view->document.id, project_.session().database(), extent(bounds.width), extent(bounds.height),
                         view->asset_state->show_collision, std::exchange(view->asset_state->regenerate_collision, false),
                         view->asset_state->material_preview);
        if (asset_drag_scene_ && asset_drag_scene_->edit.view == view->id && asset_drag_scene_->world) {
            try {
                preview->set_drag_world(&*asset_drag_scene_->world, asset_drag_scene_->revision);
            } catch (std::exception const& error) {
                reject_asset_drag_preview(error);
            }
        }
        workspace.set_live_asset_preview(preview->state());
        return preview.get();
    }

    void bind_commands(Workspace& workspace, HostId host) {
        workspace.set_capture_pending(static_cast<bool>(viewport_capture_));
        workspace.set_viewport_input([this, host](ui::InputEvent const& event, ui::Rect bounds) {
            HostScope const scope(context_host_, host);
            if (!active_level_id())
                return ui::InputReply::Ignored;
            return viewport_pointer(event, bounds);
        });
        workspace.set_asset_document_input([this, host](ui::InputEvent const& event) {
            auto const found = document_previews_.find(views_.active(host));
            return found != document_previews_.end() && found->second->input(event);
        });
        workspace.set_command_sink([this, host](WorkspaceCommand command) {
            auto const* event = std::get_if<Event>(&command);
            auto const* asset = std::get_if<AssetEvent>(&command);
            bool const  refresh = asset && asset->action == AssetAction::BrowseRefresh;
            if (refresh || (event && (event->action == Action::Save || event->action == Action::SaveAll || event->action == Action::Close ||
                                      event->action == Action::OpenFile || history_command(event->action) ||
                                      event->action == Action::ProjectHistory || event->action == Action::CompareRenderers ||
                                      event->action == Action::PlayScene || event->action == Action::PlaySceneWalking ||
                                      event->action == Action::PlaySceneWithoutPlayer || event->action == Action::ToggleSimulation ||
                                      event->action == Action::DetachDocument || event->action == Action::RedockDocument))) {
                if (host || refresh) {
                    main_window().workspace.commit_pending_input();
                }
                for (auto& tool : windows_.secondary()) {
                    if ((tool->host != host || refresh) && !tool->closing) {
                        tool->workspace.commit_pending_input();
                    }
                }
            }
            auto source = host;
            if (event || asset) {
                if (auto const* tool = windows_.secondary(host); tool && tool->panel && *tool->panel < DockPanel::Content) {
                    source = panel_source(*tool);
                }
            }
            actions_.push(source, project_.generation(), std::move(command));
        });
    }

    EditorWindow& host_window(HostId host) {
        auto* secondary = windows_.secondary(host);
        return secondary ? *secondary : main_window();
    }

    Workspace& host_workspace(HostId host) { return host_window(host).workspace; }

    void process_editor_actions() {
        TAJS_PROFILE_SCOPE_CATEGORY("Editor commands", diagnostics::Category::Editor);
        while (!closed_) {
            auto entry = actions_.next(project_.generation());
            if (!entry) {
                return;
            }
            auto const host = entry->host;
            if (host && !windows_.secondary(host)) {
                continue;
            }
            HostScope const scope(context_host_, host);
            try {
                if (auto* command = std::get_if<WorkspaceCommand>(&entry->action)) {
                    std::visit([this, host](auto const& intent) { dispatch_intent(intent, host); }, *command);
                } else {
                    if (entry->completes_transition) {
                        end_transition();
                    }
                    std::get<Continuation>(entry->action)();
                }
            } catch (graphics::DeviceRemovedError const&) {
                throw;
            } catch (std::exception const& error) {
                core::log_format(core::LogLevel::Warning, "editor", "Editor action failed: {}", error.what());
                host_workspace(host).set_status(wide(error.what()));
                // Resynchronize controls that optimistically displayed the rejected edit.
                sync_document();
            }
        }
    }

    void begin_transition(HostId host) {
        for (auto& [id, current] : scene_runtimes_) {
            if (auto const& play = current.viewport.play()) {
                play->release_input();
            }
        }
        actions_.pause(host);
        if (host != main_document_host) {
            main_window().window.set_enabled(false);
        }
        for (auto const& window : windows_.secondary()) {
            if (window->host != host && !window->closing) {
                window->window.set_enabled(false);
            }
        }
    }

    void end_transition() noexcept {
        if (!actions_.transition()) {
            return;
        }
        actions_.resume();
        main_window().window.set_enabled(true);
        for (auto const& window : windows_.secondary()) {
            if (!window->closing) {
                window->window.set_enabled(true);
            }
        }
    }

    bool accepts_source(ViewId id, HostId host) const {
        if (!id) {
            return true;
        }
        auto const* view = views_.find(id);
        return view && view->host == host && views_.active(host) == id;
    }

    void dispatch_intent(Event const& event, HostId host) {
        if (accepts_source(event.view, host)) {
            dispatch(event);
        }
    }

    void dispatch_intent(AssetEvent const& event, HostId host) {
        if (accepts_source(event.view, host)) {
            if (scene_runtime().viewport.live() && event.action != AssetAction::BrowseOpen && event.action != AssetAction::FindReferences) {
                context_workspace().set_status(L"The live World is read-only. Stop or edit in another viewport.");
                return;
            }
            dispatch_native_asset(event);
        }
    }

    void dispatch_intent(PanelCommand const& command, HostId host) {
        if (actions_.transition()) {
            return;
        }
        auto* panel = panel_window(command.panel);
        switch (command.action) {
            case PanelAction::Detach:
                if (!panel) {
                    auto const where = command.screen_drop ? command.screen_drop : host_window(host).window.screen_point({100.F, 115.F});
                    if (where) {
                        detach_panel(command.panel, host, *where);
                    }
                }
                break;
            case PanelAction::Dock:
                if (panel && panel->host == host) {
                    if (command.screen_drop) {
                        dock_panel(*panel, *command.screen_drop);
                    } else if (command.side) {
                        main_window().workspace.dock_panel(command.panel, *command.side);
                        finish_panel_dock(*panel);
                    }
                }
                break;
            case PanelAction::Close:
                if (panel && panel->host == host) {
                    auto& source = host_workspace(panel_source(*panel));
                    source.hide_panel(command.panel);
                    preferences_.workspace = source.layout_preferences();
                    preferences_.floating_panels[static_cast<unsigned>(command.panel)].reset();
                    windows_.retire(*panel);
                    sync_floating_panels();
                    save_preferences();
                }
                break;
            case PanelAction::Activate:
                if (panel) {
                    panel->window.show(activate_tool_windows_);
                }
                break;
        }
    }

    void dispatch_intent(DocumentCommand const& command, HostId host) {
        if (actions_.transition()) {
            return;
        }
        if (command.action == DocumentAction::Open) {
            open_document(command.document);
            return;
        }
        auto const* view = views_.find(command.view);
        if (!view || view->document != command.document || (view->host != host && command.action != DocumentAction::Activate)) {
            return;
        }
        switch (command.action) {
            case DocumentAction::Open:
                break;
            case DocumentAction::Activate:
                activate_document(command.view);
                break;
            case DocumentAction::Close:
                request_close_document(command.view);
                break;
            case DocumentAction::Detach:
                detach_document(command.view, command.screen_drop);
                break;
            case DocumentAction::Dock:
                if (command.screen_drop && windows_.document_dock_target(*command.screen_drop)) {
                    dock_document(command.view);
                }
                break;
        }
    }

    void report_dialog_enqueue_failure(std::string_view detail, bool releases_transition) noexcept {
        if (releases_transition) {
            end_transition();
        }
        core::log_format(core::LogLevel::Warning, "editor", "Could not queue editor dialog action: {}", detail);
        try {
            main_window().workspace.set_status(L"Could not queue the editor dialog action.");
        } catch (...) {
            // Diagnostics must not escape the window callback.
        }
    }

    template <class MakeAction>
    void enqueue_dialog_action(MakeAction&& make_action, bool releases_transition = false, HostId host = {}) noexcept {
        try {
            actions_.push(host, project_.generation(), std::function<void()>(std::forward<MakeAction>(make_action)()), releases_transition);
        } catch (std::exception const& error) {
            report_dialog_enqueue_failure(error.what(), releases_transition);
        } catch (...) {
            report_dialog_enqueue_failure("unknown error", releases_transition);
        }
    }

    FrameInput update_frame_input(float elapsed) {
        while (!import_pending() && !actions_.transition() && !content_imports_.empty()) {
            auto import = std::move(content_imports_.front());
            content_imports_.pop_front();
            auto const      host = windows_.secondary(import.host) ? import.host : main_document_host;
            HostScope const scope(context_host_, host);
            try {
                if (!import.request.additional_sources.empty() || assets::native_import_source_kind(import.request.source)) {
                    choose_native_import(std::move(import.request));
                } else {
                    context_workspace().set_status(L"No native importer for " + import.request.source.filename().wstring());
                }
            } catch (std::exception const& error) {
                context_workspace().set_status(wide(error.what()));
            }
        }
        return measure_host(main_window(), elapsed);
    }

    FrameInput measure_host(EditorWindow& host, float elapsed) {
        auto const extent = host.measure();
        if (extent.client.cx > 0 && extent.client.cy > 0 && active_level_id() && scene_runtime().viewport.publication_pending()) {
            sync_scene_host(host.host);
        }
        bool moving = false;
        if (scene_runtime().viewport.playing()) {
            host.window.suspend_scene_input();
            host.update_dirty();
            return {extent, false};
        }
        if (actions_.transition() || !host.workspace.viewport_input_allowed()) {
            host.window.suspend_scene_input();
            if (active_level_id()) {
                finish_move(true);
                update_terrain_preview();
            }
        } else {
            handle_keys();
            if (active_level_id()) {
                for (auto const& event : host.window.take_pointer_events()) {
                    gpu_->diagnostics.view()->follow_scene(views_.active(host.host));
                    handle_pointer(event, extent.viewport);
                }
                update_terrain_preview();
                moving = update_camera(elapsed);
                if (moving)
                    gpu_->diagnostics.view()->follow_scene(views_.active(host.host));
                auto& viewport = scene_runtime().viewport;
                if (moving && viewport.available() && (viewport.simulating() || viewport.world().cell_source)) {
                    viewport.set_camera(scene_view(), scene_view().camera, false);
                }
            }
        }
        sync_navigation(host.workspace);
        host.update_dirty();
        return {extent, moving};
    }

    bool step_script(UiScript& script, UiScriptState& state, Clock::time_point tick, std::chrono::milliseconds& delay) {
        auto const script_window = [this](std::string_view name) -> EditorWindow* {
            if (name == "main") {
                return &main_window();
            }
            if (name == "diagnostics") {
                return panel_window(DockPanel::Diagnostics);
            }
            if (name == "details") {
                return panel_window(DockPanel::Details);
            }
            if (name == "preferences") {
                auto const  key = project_.session().settings_document().value_or(DocumentKey{DocumentKind::ProjectSettings, {}});
                auto const* view = views_.find(key);
                return view ? windows_.secondary(view->host) : nullptr;
            }
            if (auto const id = assets::parse_asset_id(name)) {
                auto const kind = project_.session().is_scene(id) ? DocumentKind::Scene : DocumentKind::Asset;
                // The original Scene can remain in main while a second viewport
                // edits the same document. Host selection must find the tool.
                for (auto const& view : views_.ordered()) {
                    if (view.host != main_document_host && view.document == DocumentKey{kind, id} && views_.active(view.host) == view.id) {
                        return windows_.secondary(view.host);
                    }
                }
            }
            return nullptr;
        };
        auto const& viewport = scene_runtime().viewport;
        state.path_samples = viewport.path_samples();
        state.probes_pending = viewport.probes_pending();
        state.temporal_pending = viewport.temporal_pending();
        auto const generation = main_window().surface->frame_generation_status();
        state.generated_frames = generation.generated_frames;
        state.frame_generation_active = generation.active;
        auto const playback = viewport.animation_playback();
        state.animation_players = playback.size();
        state.animations_playing =
            static_cast<std::uint64_t>(std::ranges::count_if(playback, [](auto const& player) { return player.playing; }));
        state.animation_time_ms =
            playback.empty() ? 0U : static_cast<std::uint64_t>(std::max(0., playback.front().time_seconds) * 1000. + .5);
        state.resident_render_views = static_cast<std::uint64_t>(
            std::ranges::count_if(scene_runtimes_, [](auto const& entry) { return entry.second.viewport.available(); }));
        state.resident_render_views += static_cast<std::uint64_t>(
            std::ranges::count_if(document_previews_, [](auto const& entry) { return entry.second->has_render_resources(); }));
        auto* const selected_host = script_window(script.host());
        if (selected_host)
            selected_host->scripted_input = true;
        state.window_handle = selected_host ? reinterpret_cast<std::uintptr_t>(selected_host->window.handle()) : 0;
        state.workspace = selected_host ? selected_host->workspace.profile() : main_window().workspace.profile();
        state.text = ui::text_layout_stats();
        state.composition = gpu_->compositor.stats();
        auto const& diagnostic = *gpu_->diagnostics.view();
        auto const  selected_render = diagnostic.selected_frame();
        auto const* selected_snapshot = diagnostic.snapshot();
        auto const  clock_seconds = [](std::optional<scene::CelestialSky> const& sky) {
            return sky ? static_cast<std::uint64_t>(std::lround(sky->clock.hours * 3600.F)) : 0U;
        };
        auto const preview_clock =
            asset_drag_scene_ && asset_drag_scene_->world && asset_drag_scene_->edit.property == "environment.clock.hours"
                ? clock_seconds(asset_drag_scene_->world->environment.celestial)
                : 0U;
        auto const& editor_camera = scene_view().camera;
        auto const& display_camera = viewport.display_camera(scene_view());
        auto const& play = viewport.play();
        auto const  live = play ? play->latest() : nullptr;
        auto const& viewport_frame = scene_runtime().completed_frame;
        auto&       tree = main_window().workspace.semantic_tree();
        state.diagnostics = {
            {"experiment_running", experiment_.valid()},
            {"experiment_ready", comparison_available()},
            {"viewport_simulating", viewport.simulating()},
            {"viewport_playing", viewport.playing()},
            {"play_epoch", live ? live->observation.version.epoch : 0},
            {"play_ticks", live ? live->observation.version.tick : 0},
            {"play_presented", live && live->view->presented()},
            {"play_has_player", play && play->has_player()},
            {"play_observing", live && live->observing},
            {"play_hud", live && !live->heading.empty()},
            {"play_checkpoint", live && live->checkpoint},
            {"play_clip", live && !live->animation.empty() ? live->animation.front().clip : 0U},
            {"play_player_x", live ? std::bit_cast<std::uint32_t>(live->observation.listener.position.x) : 0U},
            {"play_player_z", live ? std::bit_cast<std::uint32_t>(live->observation.listener.position.z) : 0U},
            {"viewport_camera_x", std::bit_cast<std::uint32_t>(display_camera.position.x)},
            {"viewport_camera_z", std::bit_cast<std::uint32_t>(display_camera.position.z)},
            {"viewport_cached_poses", viewport.cached_pose_updates()},
            {"viewport_sections", viewport.world().sections.size()},
            {"viewport_animation_layout", viewport.world().animation_layout != nullptr},
            {"viewport_dynamic_sections",
             viewport.world().animation_layout ? viewport.world().animation_layout->dynamic_sections.size() : 0},
            {"viewport_fps_visible", tree.find("viewport.timing") != nullptr},
            {"viewport_gpu_visible", tree.find("viewport.gpu_timing") != nullptr},
            {"viewport_record_ns", viewport_frame ? viewport_frame->record_begin_ns : 0},
            {"viewport_cpu_record_ns", viewport_frame ? viewport_frame->record_end_ns - viewport_frame->record_begin_ns : 0},
            {"viewport_gpu_us", viewport_frame ? static_cast<std::uint64_t>(viewport_frame->scene_gpu_ms().value_or(0) * 1000.) : 0},
            {"viewport_cadence_us", viewport_frame ? static_cast<std::uint64_t>(viewport_frame->viewport_seconds * 1.e6) : 0},
            {"viewport_settings_id", viewport_frame ? viewport_frame->render_settings_identity : 0},
            {"diagnostics_open", panel_window(DockPanel::Diagnostics) != nullptr},
            {"diagnostics_frozen", diagnostic.frozen},
            {"diagnostics_snapshot_tick", selected_snapshot ? selected_snapshot->captured_at : 0},
            {"diagnostics_live_tick", diagnostic.live ? diagnostic.live->captured_at : 0},
            {"diagnostics_selected_frame", selected_render ? selected_render->frame_id : 0},
            {"diagnostics_selected_view", selected_render ? selected_render->context.view_id : 0},
            {"diagnostics_completion_sequence", completion_cursor_},
            {"diagnostics_capture_state", static_cast<std::uint64_t>(diagnostic.session.state)},
            {"diagnostics_capture_id", diagnostic.session.session_id},
            {"diagnostics_capture_frames", diagnostic.session.frame_count},
            {"diagnostics_capture_truncated", diagnostic.session.truncated},
            {"import_pending", import_pending()},
            {"diagnostics_worker_busy", diagnostic.worker_busy},
            {"active_view", views_.active(main_document_host)},
            {"camera_preview_entity", viewport.world().camera_entity},
            {"viewport_camera_near", std::bit_cast<std::uint32_t>(display_camera.near_distance_m)},
            {"viewport_camera_far", std::bit_cast<std::uint32_t>(display_camera.far_distance_m)},
            {"viewport_camera_projection", static_cast<std::uint64_t>(display_camera.projection_kind)},
            {"editor_camera_x", std::bit_cast<std::uint32_t>(editor_camera.position.x)},
            {"editor_camera_y", std::bit_cast<std::uint32_t>(editor_camera.position.y)},
            {"editor_camera_z", std::bit_cast<std::uint32_t>(editor_camera.position.z)},
            {"editor_camera_yaw", std::bit_cast<std::uint32_t>(editor_camera.yaw)},
            {"editor_camera_pitch", std::bit_cast<std::uint32_t>(editor_camera.pitch)},
            {"sky_clock_seconds", clock_seconds(viewport.world().environment.celestial)},
            {"sky_clock_preview_seconds", preview_clock},
            {"terrain_preview", scene_runtime().terrain_gesture && scene_runtime().terrain_gesture->preview}};
        if (viewport_frame) {
            auto const& pages = viewport_frame->workload.detail_pages;
            auto const& shadows = viewport_frame->plan.shadow_work;
            state.diagnostics["viewport_page_uploads"] = pages.uploads;
            state.diagnostics["viewport_page_backing_denied"] = pages.backing_denied;
            state.diagnostics["viewport_local_shadow_regions"] = shadows.draw_regions;
            state.diagnostics["viewport_local_shadow_pages"] = shadows.updated_pages;
            for (std::size_t i = 0; i < renderer::stages.size(); ++i) {
                state.diagnostics[std::format("viewport_gpu_{}_us", renderer::stages[i].key)] =
                    static_cast<std::uint64_t>(viewport_frame->timings.milliseconds[i] * 1000.);
            }
        }
        auto const detached_asset = [this](assets::AssetId id) -> ui::Tree* {
            auto const* view = views_.find(scene::DocumentKey{scene::DocumentKind::Asset, id});
            auto*       host = view && view->host != main_document_host ? windows_.secondary(view->host) : nullptr;
            return host && !host->closing ? &host->workspace.semantic_tree() : nullptr;
        };
        auto const drop_file = [this](std::vector<std::filesystem::path> sources, ui::Point point) {
            return queue_file_import(main_window(), std::move(sources), point);
        };
        auto const camera_step = [this](float forward, float right, float up, float yaw, float pitch) {
            if (!active_level_id() || scene_runtime().viewport.playing() || !scene_runtime().viewport.available() ||
                actions_.transition()) {
                return false;
            }
            auto camera = scene_view().camera;
            camera.turn(yaw, pitch);
            camera.move(forward, right, up);
            set_viewport_camera(camera, false);
            return true;
        };
        auto const input_dispatch = [script_window, name = std::string(script.host())](ui::InputEvent const& event) {
            auto* host = script_window(name);
            return host && host->workspace.input(event);
        };
        auto const host_tree = [script_window](std::string_view name) -> ui::Tree* {
            auto* host = script_window(name);
            return host ? &host->workspace.semantic_tree() : nullptr;
        };
        auto const close_host = [script_window](std::string_view name) {
            auto* host = script_window(name);
            return host && host->role != WindowRole::Main && PostMessageW(host->window.handle(), WM_CLOSE, 0, 0) != FALSE;
        };
        auto const pause_animations = [&] {
            if (viewport.live()) {
                return;
            }
            for (auto const& player : playback) {
                if (player.playing) {
                    scene_view().editor_world()->play(player.entity, false);
                }
            }
        };
        if (script.step(main_window().workspace.semantic_tree(), state, detached_asset, tick, drop_file, camera_step, input_dispatch,
                        host_tree, close_host, pause_animations)) {
            return true;
        }

        delay = script.delay_remaining(tick);
        if (delay.count() == 0 && script.waiting_for_frame(state.presented)) {
            main_window().dirty = true;
        }
        return false;
    }

    // Wake on messages, the first available dependency or a scheduling
    // deadline. Never park the UI with another host already ready to record.
    struct FrameWake {
        Clock::time_point deadline = Clock::time_point::max();
        HANDLE            event = nullptr;
        EditorWindow*     surface = nullptr;

        void arm(HANDLE handle, EditorWindow* owner = nullptr) {
            if (!event) {
                event = handle;
                surface = owner;
            }
        }
        void wait(platform::MessageTimer& timer, Clock::time_point until) const {
            auto const limit = std::min(deadline, until);
            if (surface) {
                TAJS_PROFILE_WAIT("Editor presentation readiness wait");
                // Consuming the latency token authorizes exactly one Present.
                if (timer.wait_until(limit, event))
                    surface->ready_event = event;
            } else if (event) {
                TAJS_PROFILE_WAIT("Editor GPU readiness wait");
                timer.wait_until(limit, event);
            } else if (deadline <= until) {
                TAJS_PROFILE_WAIT("Editor frame-limit pacing");
                timer.wait_until(limit);
            } else {
                TAJS_PROFILE_WAIT("Editor idle event wait");
                timer.wait_until(limit);
            }
        }
    };

    bool host_ready(EditorWindow& host, SIZE client, ViewportWork const& work, Clock::time_point now, FrameWake& wake) {
        host.set_frame_limit(preferences_.frame_limit);
        host.dirty |= std::exchange(host.retry_present, false);
        if (client.cx <= 0 || client.cy <= 0)
            return false;
        // A redraw while a new scene is due must ride that scene's Present.
        // Reusing the previous image here would consume its refresh slot.
        if (work.waiting_for_submission) {
            auto const& view = scene_runtime().viewport.render_view();
            if (auto event = gpu_->device.submission_event(view->submission))
                wake.arm(event);
            else
                wake.deadline = now;
            return false;
        }
        // RGP captures the next Present in this process. Briefly defer a
        // detached diagnostics repaint so the selected scene presents first.
        if (!work.render && !work.refresh_overlay && gpu_->diagnostics.view()->profile.triggering() &&
            host.workspace.diagnostics_visible()) {
            wake.deadline = std::min(wake.deadline, now + std::chrono::milliseconds(16));
            return false;
        }
        if (!host.dirty && !work.render && !work.refresh_overlay)
            return false;
        if (now < host.next_frame) {
            wake.deadline = std::min(wake.deadline, host.next_frame);
            return false;
        }
        bool const resizing =
            host.surface && host.surface->needs_resize(static_cast<unsigned>(client.cx), static_cast<unsigned>(client.cy));
        if (resizing || (host.role != WindowRole::Main && !work.render)) {
            if (auto event = gpu_->device.submission_event(host.submission)) {
                wake.arm(event);
                return false;
            }
        }
        if (auto event = gpu_->device.frame_slot_event()) {
            wake.arm(event);
            return false;
        }
        if (host.surface && !resizing) {
            if (auto event = host.surface->frame_ready_event(); event && event != host.ready_event) {
                auto const result = platform::wait_for_messages_or_event(event, 0);
                if (result == WAIT_FAILED)
                    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Check presentation readiness");
                if (result != WAIT_OBJECT_0) {
                    wake.arm(event, &host);
                    return false;
                }
                host.ready_event = event;
            }
        }
        return true;
    }

    bool main_frame_due(FrameInput const& input, ViewportWork const& work, platform::MessageTimer& timer, Clock::time_point tick,
                        Clock::time_point start, std::chrono::milliseconds script_delay, bool focus_changed, FrameWake& wake) {
        using namespace std::chrono_literals;
        auto& host = main_window();
        if (host_ready(host, input.extent.client, work, start, wake))
            return true;
        if (!batch_.empty() || focus_changed)
            return false;
        if (!work.pending && !host.dirty)
            host.last_present = {};
        bool const background = import_pending() || normal_comparison_ || navigation_job_ || experiment_.valid() ||
                                gpu_->thumbnails.pending() || work.pipelines.state == PipelinePreparation::State::Pending ||
                                std::ranges::any_of(windows_.secondary(), [](auto const& window) { return window->closing.load(); });
        bool const animate = input.moving_camera || work.live_updates || std::ranges::any_of(windows_.secondary(), [](auto const& w) {
                                 return w->viewport_pending && !w->closing && w->window.presentable();
                             });
        auto const interval = viewport_capture_                                   ? 4ms
                              : animate                                           ? 16ms
                              : background                                        ? 32ms
                              : project_.session().settings().diagnostics.enabled ? 200ms
                                                                                  : 1000ms;
        auto const deadline = script_delay > 0ms ? std::min(start + interval, tick + script_delay) : start + interval;
        wake.wait(timer, deadline);
        return false;
    }

    bool resize_surface(EditorWindow& host, SIZE client) {
        if (!host.surface)
            host.surface = gpu_->device.create_presentation_surface(host.window.handle());
        auto const width = static_cast<unsigned>(client.cx);
        auto const height = static_cast<unsigned>(client.cy);
        if (!host.surface->needs_resize(width, height)) {
            return true;
        }
        if (!gpu_->device.try_resize_surface(*host.surface, width, height)) {
            return false;
        }
        host.ready_event = nullptr;
        return true;
    }

    void update_pipeline_status(EditorWindow& host, ViewportWork const& work) {
        if (!work.pending) {
            ++scene_runtime().cadence_epoch;
        }
        host.workspace.set_pipeline_status(wide(work.pipelines.detail), work.pipelines.state == PipelinePreparation::State::Failed,
                                           gpu_->device.diagnostics_status().gpu_validation);
        host.dirty |= host.workspace.consume_present_dirty();
    }

    SceneViewport::Request snapshot_scene(SIZE size, ViewportWork const& work) {
        auto& runtime = scene_runtime();
        auto& viewport = runtime.viewport;
        if (!viewport.available()) {
            return {};
        }
        if (viewport.playing()) {
            return viewport.request(size, work, viewport.display_camera(scene_view()), {}, {});
        }
        if (work.render || work.refresh_overlay) {
            XMFLOAT2 const extent{static_cast<float>(size.cx), static_cast<float>(size.cy)};
            auto&          overlay = runtime.overlay;
            overlay.clear();
            bool const previewing_camera = scene_view().preview_camera != 0;
            if (!previewing_camera && viewport.frame().output != Output::ShadowMap) {
                draw_view_orientation(scene_view().camera, extent, overlay);
                if (auto const& sim = viewport.simulation()) {
                    if (sim->selected() && viewport.selection_bounds()) {
                        draw_component_guides(sim->session().level(), sim->selected(), scene_view().camera, extent, overlay);
                    }
                } else if (runtime.selection_world) {
                    draw_component_guides(level_document(), scene_view().document->primary(), scene_view().camera, extent, overlay);
                }
                if (!viewport.simulating() && scene_view().navigation_tools && !scene_view().source_edit && runtime.navigation.document &&
                    runtime.navigation.document->navigation) {
                    draw_navigation(*runtime.navigation.document->navigation, runtime.navigation.samples, runtime.navigation.edges,
                                    scene_view().camera, extent, overlay);
                }
                if (asset_drag_scene_ && asset_drag_scene_->edit.view == views_.active(context_host_) &&
                    asset_drag_scene_->edit.action == AssetAction::Place && asset_drag_scene_->world) {
                    draw_placement_outline(*asset_drag_scene_->world,
                                           asset_position(asset_drag_scene_->world->bounds, asset_drag_scene_->edit.viewport_drop),
                                           scene_view().camera, extent, overlay);
                }
            }
            if (auto const gizmo = previewing_camera ? std::nullopt : viewport_gizmo(extent)) {
                draw_transform_gizmo(*gizmo, extent, scene_view().transform_tool, runtime.gesture.active_axis(), overlay);
            }
            if (!viewport.simulating() && !previewing_camera && scene_view().terrain_sculpt && runtime.terrain_cursor) {
                auto const& cursor = *runtime.terrain_cursor;
                auto const& stroke = runtime.terrain_gesture;
                auto const& source =
                    stroke && stroke->preview && stroke->target.entity == cursor.target.entity ? stroke->preview : cursor.target.source;
                auto const& brush = stroke ? stroke->brush : scene_view().terrain_brush;
                draw_terrain_brush(*source, cursor.target.transform, cursor.position, brush.radius_m, stroke.has_value(),
                                   cursor.includes_cutouts, scene_view().camera, extent, overlay);
            }

            auto        snapshot = viewport.request(size, work, viewport.display_camera(scene_view()),
                                                    previewing_camera ? std::nullopt : viewport.selection_bounds(), overlay);
            auto const& inspector = scene_view().path_inspector;
            if (!viewport.simulating() && inspector.output == snapshot.frame.output)
                snapshot.pick = inspector.pending;
            return snapshot;
        }
        return viewport.request(size, work, viewport.display_camera(scene_view()), {}, {});
    }

    void queue_host_frame(EditorWindow& host, WindowExtent extent, ViewportWork work, AssetDocumentPreview* preview,
                          Clock::time_point start) {
        host.diagnostic_context = gpu_->diagnostics.context(host.host, views_.active(host.host), update_id_);
        if (auto const* view = views_.find(views_.active(host.host))) {
            gpu_->diagnostics.register_view(
                view->id, std::format("{}#{}:{}", native_project() ? utf8(native_project()->path().wstring()) : "unsaved",
                                      static_cast<unsigned>(view->document.kind), assets::asset_id_string(view->document.id)));
        }
        auto& runtime = scene_runtime();
        host.diagnostic_context.cadence_epoch = runtime.cadence_epoch;
        auto                            level = snapshot_scene(extent.viewport, work);
        AssetDocumentPreview::Recording asset;
        if (preview) {
            preview->set_diagnostic_context(host.diagnostic_context);
            asset = preview->snapshot();
        }
        auto const& ui_draw = host.workspace.draw_list();
        auto const  revision = host.workspace.profile().draws;
        if (!host.ui_snapshot || host.ui_revision != revision) {
            host.ui_snapshot = std::make_shared<ui::DrawList const>(ui_draw);
            host.ui_revision = revision;
        }
        auto                                               draw = host.ui_snapshot;
        std::unordered_map<ui::TextureId, assets::AssetId> tokens;
        for (auto const& item : draw->commands()) {
            if (item.type == ui::DrawType::Image) {
                if (auto id = host.workspace.native_asset_for_thumbnail(item.texture))
                    tokens.emplace(item.texture, id);
            }
        }
        host.workspace.consume_present_dirty();
        host.dirty = false;
        work.pipelines.detail = {};
        batch_.emplace_back([this, &host, extent, work, start, level = std::move(level), preview, asset = std::move(asset),
                             draw = std::move(draw), tokens = std::move(tokens), vsync = preferences_.vsync]() mutable {
            TAJS_PROFILE_SCOPE_CATEGORY("Host frame recording", diagnostics::Category::Editor);
            host.retry_present = true;
            // Docking can retire the HWND while this request holds the only
            // pending world. Apply it to the shared view before skipping presentation.
            try {
                level.prepare(extent.viewport, work, host.diagnostic_context);
            } catch (graphics::DeviceRemovedError const&) {
                throw;
            } catch (std::exception const& error) {
                if (!level.target)
                    throw;
                level.target->set_pipeline_status({PipelinePreparation::State::Failed, error.what()});
                core::log_format(core::LogLevel::Warning, "editor", "Viewport preparation failed: {}", error.what());
                work.render = work.refresh_overlay = false;
                // Let preview_texture expose the last usable image if the
                // replacement failed before it displaced that publication.
                if (!dynamic_cast<MaterialTextureAllocationError const*>(&error) &&
                    !dynamic_cast<graphics::GpuResourceOutOfMemory const*>(&error))
                    level.target.reset();
            }
            if (level.target && work.refresh_overlay)
                level.target->retry_overlay = true;
            if (closed_ || host.closing || !resize_surface(host, extent.client))
                return;
            if (auto event = host.surface->frame_ready_event(); event && event != host.ready_event) {
                if (WaitForSingleObject(event, 0U) == WAIT_TIMEOUT)
                    return;
                host.ready_event = event;
            }
            auto admission = work.render && level.play ? level.play->view->admit(level.play->observation.version) : std::nullopt;
            if (work.render && level.play && !admission) {
                return;
            }
            auto* commands = gpu_->device.try_begin_frame();
            if (!commands)
                return;
            bool sampled = false;
            try {
                std::vector<ui::ImageBinding> images;
                host.scene_renderer_id = host.scene_image_id = 0;
                // Composition can still sample a settled image after its last
                // scene fence. Pin the view for every use, including reuse.
                if (level.target)
                    gpu_->device.retain_recording_owner(level.target);
                auto const view = host.diagnostic_context.view_id;
                if (work.render && gpu_->gpa->requested(view))
                    sampled = gpu_->gpa->begin(view, gpu_->device.recording_snapshot().recording_id, gpu_->device.native(), *commands);
                try {
                    if (work.render && level.play) {
                        diagnostics::instant("Play render", diagnostics::Category::Render);
                    }
                    level.record(work);
                } catch (graphics::GpuResourceOutOfMemory const& error) {
                    // A required attachment may first be allocated here, after
                    // World publication. Discard this recording only. The host
                    // will present the failure with Retry on its next UI pass.
                    if (sampled)
                        gpu_->gpa->cancel();
                    gpu_->device.cancel_recording();
                    level.target->set_pipeline_status({PipelinePreparation::State::Failed, error.what()});
                    core::log_format(core::LogLevel::Warning, "editor", "Viewport recording failed: {}", error.what());
                    return;
                }
                if (sampled)
                    gpu_->gpa->end_sample();
                std::optional<FrameGenerationPresentation> generation;
                if (level.target && level.target->renderer) {
                    auto& gpu = *level.target->renderer;
                    host.scene_renderer_id = gpu.diagnostics_id();
                    host.scene_image_id = gpu.last_recorded_frame_id();
                    if (auto image = gpu.preview_texture(); image.resource)
                        images.push_back({.id = Workspace::viewport_texture, .resource = image.resource, .format = PreviewTexture::format});
                    if (work.render) {
                        if (auto input = gpu.frame_generation_inputs()) {
                            generation = FrameGenerationPresentation{
                                .input = *input, .scene = gpu.hudless_texture().resource, .overlay = gpu.overlay_texture().resource};
                        }
                    }
                }
                if (asset) {
                    asset(images);
                    host.scene_renderer_id = preview->diagnostics_id();
                    host.scene_image_id = preview->scene_image_id();
                }
                auto context = host.diagnostic_context;
                context.view_id = 0;
                gpu_->thumbnails.set_diagnostic_context(context);
                gpu_->thumbnails.append(gpu_->device, *commands, *draw, tokens, images);
                host.present(gpu_->device, gpu_->compositor, *draw, *commands, extent, images, vsync, work.render, start,
                             generation ? &*generation : nullptr);
                if (admission) {
                    level.play->submitted(host.scene_image_id, admission->commit());
                }
                if (preview) {
                    preview->recording_submitted();
                }
                if (sampled)
                    gpu_->gpa->submitted(gpu_->device.last_submission_snapshot());
                host.retry_present = false;
                if (work.render || work.refresh_overlay)
                    level.target->submission = host.submission;
                if (host.role == WindowRole::Main) {
                    main_presented_ = true;
                    main_rendered_ = work.render;
                }
            } catch (...) {
                if (sampled)
                    gpu_->gpa->cancel();
                if (gpu_->device.is_recording())
                    gpu_->device.cancel_recording();
                throw;
            }
        });
    }

    void bind_host(EditorWindow& host) {
        bind_commands(host.workspace, host.host);
        host.workspace.set_tab_drag_preview(
            [this, &host](std::optional<core::Point> screen, std::wstring_view title, std::wstring_view action, bool floating) {
                return windows_.preview_tab_drag(host, screen, title, action, floating);
            },
            [this](core::Point screen) { return windows_.document_dock_target(screen); },
            [this](DockPanel panel, core::Point screen) { return windows_.panel_dock_target(panel, screen); });
        if (host.panel) {
            host.window.set_bounds_completed([this, &host] { update_floating_panel_bounds(host); });
        }
        host.workspace.bind_diagnostics(gpu_->diagnostics.view());
        host.workspace.set_asset_drag_router([this, &host](ContentEntry const& entry, ui::Point point, AssetDragPhase phase) {
            windows_.route_asset_drag(host, entry, point, phase);
        });
        host.workspace.set_asset_drop_preview(
            [this, &host](assets::AssetId asset, ui::Point point, ui::Rect viewport) -> std::optional<AssetDropIntent> {
                HostScope const scope(context_host_, host.host);
                try {
                    return viewport_asset_target(asset, point, viewport);
                } catch (std::exception const& error) {
                    core::log_format(core::LogLevel::Debug, "editor", "Could not locate the asset drop target: {}", error.what());
                    return std::nullopt;
                }
            },
            [this](std::optional<AssetEvent> edit) { asset_drag_hover_ = std::move(edit); });
        host.workspace.set_property_preview([this](std::optional<AssetEvent> edit) { property_drag_hover_ = std::move(edit); });
        host.workspace.set_asset_preview_lookup([this](assets::AssetId id) {
            auto found = thumbnail_status_.find(id);
            return found == thumbnail_status_.end() ? AssetPreviewStatus{AssetPreviewState::Loading, {}} : found->second;
        });
        if (host.role != WindowRole::Panel || host.panel == DockPanel::Content) {
            host.set_file_import_handler([this, &host](ui::Point const point, std::vector<std::filesystem::path> paths) {
                static_cast<void>(queue_file_import(host, std::move(paths), point));
            });
        }
    }

    std::unique_ptr<EditorWindow> create_window(WindowRole role) {
        auto window = windows_.create(gpu_->device, role);
        bind_host(*window);
        return window;
    }

    void open_asset_document(assets::AssetId asset) { open_document({DocumentKind::Asset, asset}); }

    ViewId open_document(DocumentKey key, bool activate = true) {
        if (key.kind == DocumentKind::Asset && project_.session().is_scene(key.id)) {
            key.kind = DocumentKind::Scene;
        }
        if (key.kind == DocumentKind::Scene) {
            key.id = project_.load_scene(key.id);
        } else if (!document_exists(key)) {
            if (key.kind == DocumentKind::ProjectSettings) {
                throw std::invalid_argument("Project Settings belongs to a different project.");
            }
            throw std::invalid_argument("The asset is no longer in the project.");
        }

        auto const* local = views_.find(key, context_host_);
        auto const  id = local ? local->id : views_.open(key, false);
        if (views_.find(id)->scene_state) {
            scene_runtimes_.try_emplace(id);
        }
        if (activate) {
            activate_document(id);
        } else {
            sync_active_document();
        }
        return id;
    }

    void activate_document(ViewId id) {
        auto const* view = views_.find(id);
        if (!view) {
            return;
        }
        auto const host = view->host;
        finish_move(false);
        views_.activate(id);
        if (view->scene_state)
            gpu_->diagnostics.view()->follow_scene(id);
        if (auto* tool = windows_.secondary(host)) {
            tool->window.show(activate_tool_windows_);
        } else if (context_host_) {
            main_window().window.show(activate_tool_windows_);
        }
        sync_active_document();
    }

    void detach_document(ViewId id, std::optional<core::Point> screen_drop) {
        auto const* view = views_.find(id);
        if (!view || view->host != HostId{}) {
            return;
        }
        finish_move(false);
        attach_detached_document(id, create_window(WindowRole::Document), screen_drop);
    }

    void open_scene_viewport(ViewId source) {
        auto       tool = create_window(WindowRole::Document);
        auto const id = views_.duplicate_scene_view(source);
        if (id) {
            scene_runtimes_.try_emplace(id);
            attach_detached_document(id, std::move(tool), std::nullopt);
        }
    }

    void attach_detached_document(ViewId id, std::unique_ptr<EditorWindow> tool, std::optional<core::Point> screen_drop) {
        auto const* view = views_.find(id);
        auto const  host = tool->host;
        if (view->scene_state) {
            tool->workspace.restore_layout(preferences_.workspace);
        }
        tool->workspace.set_native_assets(project_.session().database());
        tool->workspace.set_assets_busy(import_pending());
        auto& detached = windows_.adopt(std::move(tool));
        views_.move(id, host);
        views_.activate(id);
        if (view->scene_state)
            gpu_->diagnostics.view()->follow_scene(id);
        detached.workspace.set_project_scenes(project_.scenes());
        sync_floating_panels();
        refresh_content_paths();
        sync_active_document();
        detached.workspace.focus_document_tab(id);
        if (screen_drop) {
            detached.window.place_near(*screen_drop);
        }
        detached.window.show(activate_tool_windows_);
    }

    void dock_document(ViewId id) {
        auto const* view = views_.find(id);
        if (!view || view->host == HostId{}) {
            return;
        }
        auto const host = view->host;
        finish_move(false);
        views_.move(id, HostId{});
        views_.activate(id);
        if (view->scene_state)
            gpu_->diagnostics.view()->follow_scene(id);
        if (auto* tool = windows_.secondary(host)) {
            windows_.retire(*tool);
        }
        sync_active_document();
        main_window().workspace.focus_document_tab(id);
        main_window().window.show(activate_tool_windows_);
    }

    ViewportCameraStore camera_store() const {
        if (!remember_projects_ || !native_project() || preferences_path_.empty())
            return {};
        return {preferences_path_.parent_path(), native_project()->descriptor().id};
    }

    Camera const& editing_camera(DocumentView const& view) const {
        auto const runtime = scene_runtimes_.find(view.id);
        return runtime != scene_runtimes_.end() ? runtime->second.viewport.editing_camera(*view.scene_state) : view.scene_state->camera;
    }

    void save_viewport_cameras(ViewportCameraStore const& store) const {
        for (auto const& view : views_.ordered()) {
            if (!view.scene_state || !view.scene_state->framed)
                continue;
            // Prefer the main viewport if a detached duplicate is still open.
            auto const* primary = views_.find(view.document, main_document_host);
            if ((primary ? primary : views_.find(view.document)) == &view)
                store.save(view.document.id, editing_camera(view));
        }
    }

    void erase_document_view(ViewId id) {
        auto const* view = views_.find(id);
        if (!view) {
            return;
        }
        auto const host = view->host;
        if (view->scene_state && view->scene_state->framed && !views_.has_other_view(view->document, id))
            camera_store().save(view->document.id, editing_camera(*view));
        views_.close(id);
        document_previews_.erase(id);
        scene_runtimes_.erase(id);
        graph_projections_.erase(id);
        inactive_views_.erase(id);
        if (auto* tool = windows_.secondary(host); tool && !views_.active(host)) {
            windows_.retire(*tool);
        }
    }

    void close_document(ViewId id) {
        erase_document_view(id);
        sync_active_document();
    }

    void erase_document_views(DocumentKey key) {
        while (auto const* view = views_.find(key)) {
            erase_document_view(view->id);
        }
    }

    bool document_exists(DocumentKey key) const {
        if (key.kind == DocumentKind::ProjectSettings) {
            return project_.session().settings_document().value_or(DocumentKey{DocumentKind::ProjectSettings, {}}) == key;
        }
        if (key.kind == DocumentKind::Scene) {
            auto const* level = project_.session().find_scene(key.id);
            return level && level->document;
        }
        return project_.session().database()->find(key.id) != nullptr;
    }

    std::wstring document_name(DocumentKey key) const {
        if (key.kind == DocumentKind::ProjectSettings) {
            return L"Settings";
        }
        if (key.kind == DocumentKind::Scene) {
            auto const* level = project_.session().find_scene(key.id);
            return level ? wide(level->name) : L"Scene";
        }
        auto const* asset = project_.session().database()->find(key.id);
        return asset ? wide(asset->name) : L"Asset";
    }

    void request_close_document(ViewId id) {
        finish_gestures(id, false);
        close_document(id);
    }

    void record_secondary_frames(float elapsed, float animation_elapsed, FrameWake& wake) {
        windows_.collect(gpu_->device);
        for (auto& host : windows_.secondary()) {
            if (host->closing || !host->window.presentable()) {
                continue;
            }
            HostScope const scope(context_host_, host->host);
            host->workspace.poll();
            auto const input = measure_host(*host, elapsed);
            tick_scene_preview(input.extent, animation_elapsed);
            auto const [client, viewport, dpi] = input.extent;
            if (client.cx <= 0 || client.cy <= 0) {
                ++scene_runtime().cadence_epoch;
                continue;
            }
            auto* const preview = prepare_asset_document(host->workspace, host->host, dpi);

            host->dirty |= preview && preview->wants_frame();
            auto& level = scene_runtime().viewport;
            auto  work = level.plan(gpu_->device, viewport, input.moving_camera);
            update_pipeline_status(*host, work);
            host->viewport_pending = work.pending;
            auto const start = Clock::now();
            if (!host_ready(*host, client, work, start, wake))
                continue;
            queue_host_frame(*host, input.extent, work, preview, start);
        }
    }

    void tick_scene_preview(WindowExtent const& extent, float elapsed) {
        if (extent.client.cx <= 0 || extent.client.cy <= 0 || extent.viewport.cx <= 0 || extent.viewport.cy <= 0 || !active_level_id() ||
            scene_runtime().viewport.playing() || scene_runtime().gesture || scene_runtime().terrain_gesture) {
            return;
        }
        auto& viewport = scene_runtime().viewport;
        try {
            viewport.tick_preview(level_document(), *project_.session().database(), scene_view(), update_id_, elapsed);
            record_animation(viewport.animation_playback(), elapsed);
            bool const finished = viewport.sky_clock_finished();
            if (std::exchange(scene_view().sky_clock_finished, finished) != finished) {
                sync_inspector();
            }
        } catch (std::exception const& error) {
            viewport.publication_failed();
            context_workspace().set_status(L"Animation: " + wide(error.what()));
        }
    }

    using PreparedPaths = std::optional<std::vector<ContentAssetPath>>;
    void set_asset_catalog(assets::AssetId selected = {}, bool const reset_selection = false, PreparedPaths prepared = {}) {
        thumbnail_status_.clear();
        main_window().workspace.set_native_assets(project_.session().database(), selected, reset_selection);
        for (auto& tool : windows_.secondary()) {
            if (reset_selection && tool->role == WindowRole::Document) {
                windows_.retire(*tool);
            } else if (!tool->closing) {
                tool->workspace.set_native_assets(project_.session().database());
            }
        }
        refresh_content_paths(std::move(prepared));
        refresh_asset_references(context_workspace().reference_target());
    }

    void refresh_content_paths(PreparedPaths prepared = {}) {
        TAJS_PROFILE_SCOPE_CATEGORY("Content paths", diagnostics::Category::Editor);
        if (!native_project()) {
            main_window().workspace.set_project_content({}, {}, {});
            for (auto& tool : windows_.secondary()) {
                if (!tool->closing) {
                    tool->workspace.set_project_content({}, {}, {});
                }
            }
            return;
        }
        auto const startup = project_.session().startup_scene();
        auto       roots = native_project()->content_mounts();
        auto       paths = prepared ? std::move(*prepared) : project_.content_paths();
        for (auto& tool : windows_.secondary()) {
            if (!tool->closing) {
                tool->workspace.set_project_content(roots, paths, startup);
            }
        }
        main_window().workspace.set_project_content(std::move(roots), std::move(paths), startup);
    }

    void refresh_asset_references(assets::AssetId asset, bool const report = false) {
        if (!asset) {
            return;
        }
        try {

            context_workspace().set_project_references(
                asset, scene::find_project_references(native_project(), asset, project_.session().database().get()), report);
        } catch (...) {
            context_workspace().set_project_references(asset, std::nullopt, report);
            if (report) {
                throw;
            }
        }
    }

    scene::NativeProject* native_project() { return project_.session().project(); }
    scene::NativeProject const* native_project() const { return project_.session().project(); }

    assets::AssetId active_level_id() const {
        auto const* view = views_.find(views_.active(context_host_));
        return view && view->document.kind == DocumentKind::Scene ? view->document.id : assets::AssetId{};
    }

    SceneDocumentViewState& scene_view() {
        auto const* view = views_.find(views_.active(context_host_));
        return view && view->scene_state ? *view->scene_state : empty_scene_view_;
    }

    SceneDocumentViewState const& scene_view() const {
        auto const* view = views_.find(views_.active(context_host_));
        return view && view->scene_state ? *view->scene_state : empty_scene_view_;
    }

    SceneDocument const& level_document() const {
        if (auto const* preview = scene_runtime().gesture.preview()) {
            return *preview;
        }
        static SceneDocument const empty_level;
        auto const*                view = views_.find(views_.active(context_host_));
        return view && view->scene_state ? graph_projection(*view).document : empty_level;
    }

    std::wstring level_name() const { return document_name({DocumentKind::Scene, active_level_id()}); }

    void list_project_scenes() {
        project_.refresh_scenes();
        main_window().workspace.set_project_scenes(project_.scenes());
        for (auto& tool : windows_.secondary()) {
            if (!tool->closing) {
                tool->workspace.set_project_scenes(project_.scenes());
            }
        }
    }

    void retire_imports() {
        // A detached preparation owns all of its inputs. It cannot publish a
        // journal or access the replacement session. Accepted writes drain first.
        writer_ = {};
        preparing_.reset();
        save_queue_.clear();
        asset_import_.retire(retired_reads_);
        for (auto& slot : batch_reads_)
            slot.reader.retire(retired_reads_);
        batch_reads_.clear();
        content_imports_.clear();
        import_batch_.reset();
        resolution_.reset();
        inspecting_import_ = false;
        cancel_batch_ = false;
        set_import_busy(false);
    }

    void reset_project_views() {
        main_window().workspace.cancel_input();
        views_.clear();
        document_previews_.clear();
        scene_runtimes_.clear();
        last_scene_availability_.reset();
        graph_projections_.clear();
        inactive_views_.clear();
        retire_imports();
        recording_.drain();
        gpu_->thumbnails.clear();
        thumbnail_status_.clear();
        list_project_scenes();
        set_asset_catalog({}, true);
    }

    // An import can still be preparing when the first Save is queued.
    // Its frozen baseline already depends on the registered project paths.
    bool saves_pending() const { return saving_.valid() || !save_queue_.empty(); }

    void require_no_pending_saves() const {
        if (saves_pending()) {
            throw std::runtime_error("Finish the queued saves before changing project files.");
        }
    }

    void open_native(std::filesystem::path const& path) {
        require_no_pending_saves();
        finish_open_gestures();
        auto const previous_store = camera_store();
        auto const opened = project_.open(path);
        if (opened.changed_project) {
            save_viewport_cameras(previous_store);
            reset_project_views();
        } else if (opened.missing_startup) {
            auto const changed = project_.session().dirty() ? scene::SessionChange{} : project_.refresh();
            sync_project_content(changed);
        }
        if (opened.level) {
            open_document({DocumentKind::Scene, opened.level});
        } else if (opened.changed_project) {
            sync_document();
        }
        if (remember_projects_ && native_project() && (opened.changed_project || opened.project_file))
            remember_project(native_project()->path(), project_name());
        if (opened.missing_startup) {
            core::log(core::LogLevel::Warning, "editor",
                      "The startup Scene is missing or has missing dependencies. Choose a saved Scene in Content.");
            context_workspace().set_status(L"Startup Scene unavailable. Check Content for missing dependencies.");
        } else {
            context_workspace().set_status((opened.project_file ? L"Opened project " : L"Opened Scene ") +
                                           (opened.project_file ? project_name() : level_name()));
        }
    }

    void open(std::filesystem::path const& source) {
        TAJS_PROFILE_SCOPE_CATEGORY("Open document transition", diagnostics::Category::Startup);
        auto const path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
        if (scene::is_native_project(path) || scene::is_native_scene(path)) {
            open_native(path);
        } else if (assets::native_import_source_kind(path)) {
            choose_native_import(ImportRequest{.source = path});
        } else {
            throw std::invalid_argument("Open a .tproject or .tscene file, or import a glTF, GLB, OBJ, or FBX.");
        }
    }

    bool level_dirty() const {
        auto const id = active_level_id();
        return id && (project_.session().dirty({DocumentKind::Scene, id}) || scene_runtime().gesture.changed());
    }

    bool save_document(DocumentKey key, HostId host = {}) {
        finish_open_gestures();
        if (!native_project()) {
            return save_project(key.kind == DocumentKind::Scene ? key.id : assets::AssetId{});
        }
        if (saves_pending() || writer_.valid()) {
            queue_save(key);
            return false;
        }
        static_cast<void>(project_.session().save(key));
        list_project_scenes();
        set_asset_catalog();
        sync_view();
        host_workspace(host).set_status(L"Saved " + document_name(key));
        return true;
    }

    bool save_as(ViewId id) {
        require_no_pending_saves();
        auto const* view = views_.find(id);
        if (!view || view->document.kind != DocumentKind::Scene) {
            return false;
        }
        auto const key = view->document;
        if (!native_project()) {
            return save_document(key);
        }
        auto const* level = project_.session().find_scene(key.id);
        auto const  path = context_window().select_scene_destination(level->path.wstring());
        if (path.empty()) {
            return false;
        }
        auto const saved = project_.session().save_scene_as(key.id, path);
        list_project_scenes();
        set_asset_catalog();
        open_document({DocumentKind::Scene, saved});
        return true;
    }

    bool save_project(assets::AssetId startup = {}) {
        finish_open_gestures();
        if (native_project()) {
            if (saves_pending() || writer_.valid()) {
                queue_save(std::nullopt);
                return false;
            }
            static_cast<void>(project_.session().save_all());
            list_project_scenes();
            set_asset_catalog();
            main_window().workspace.set_status(L"Saved project");
            sync_view();
            return true;
        }
        if (writer_.valid()) {
            context_workspace().set_status(L"Finish the current import before creating the project.");
            return false;
        }
        auto const destination = context_window().select_project_destination(L"Project.tproject");
        if (destination.empty()) {
            return false;
        }
        auto const id = project_.save_as_project(destination, startup ? startup : active_level_id());
        if (remember_projects_)
            remember_project(native_project()->path(), project_name());
        if (auto const* settings = views_.find(DocumentKey{DocumentKind::ProjectSettings, {}})) {
            close_document(settings->id);
        }
        retire_imports();
        list_project_scenes();
        set_asset_catalog();
        if (active_level_id() == id) {
            refresh_scene_render();
        }
        sync_document();
        main_window().workspace.set_status(L"Saved " + destination.filename().wstring());
        return true;
    }

    using Continuation = EditorActionQueue::Continuation;

    void confirm_leave(std::wstring message, std::function<bool()> save_action, Continuation proceed, std::wstring accept = L"Save") {
        auto const host = context_host_;
        host_workspace(host).show_prompt(
            L"Unsaved changes", std::move(message),
            [this, host, save_action = std::move(save_action), proceed = std::move(proceed)](unsigned answer) mutable {
                enqueue_dialog_action(
                    [&] {
                        return [answer, save_action = std::move(save_action), proceed = std::move(proceed)]() mutable {
                            if (answer == 1U || (answer == 0U && save_action())) {
                                proceed();
                            }
                        };
                    },
                    true, host);
            },
            std::move(accept));
        begin_transition(host);
    }

    void finish_before_project_change(Continuation proceed) {
        if (saves_pending()) {
            after_save_ = std::move(proceed);
            cancel_batch_ = true;
            context_workspace().set_status(L"Finishing the current save…");
            return;
        }
        finish_open_gestures();
        if (project_.session().dirty()) {
            confirm_leave(L"Save project drafts before leaving?", [this] { return save_project(); }, std::move(proceed));
        } else {
            proceed();
        }
    }

    void finish_before_application_close() {
        finish_before_project_change([this] {
            if (preferences_view_ && Workspace::preferences_dirty(*preferences_view_)) {
                confirm_leave(
                    L"Apply editor and cache preferences before exiting?", [this] { return apply_pending_preferences(); },
                    [this] { closed_ = true; }, L"Apply");
            } else {
                closed_ = true;
            }
        });
    }

    bool import_pending() const {
        return saving_.valid() || writer_.valid() || resolution_ || asset_import_.pending() || !batch_reads_.empty();
    }

    void import_progress(std::wstring const& label, bool cancellable = false) {
        std::function<void()> cancel;
        if (cancellable) {
            cancel = [this] {
                if (inspecting_import_) {
                    cancel_inspection_ = true;
                } else if (import_batch_) {
                    cancel_batch_ = true;
                    import_progress(L"Finishing the current group…");
                }
            };
        }
        main_window().workspace.set_import_progress(label, cancel);
        for (auto const& host : windows_.secondary()) {
            if (!host->closing) {
                host->workspace.set_import_progress(label, cancel);
            }
        }
    }

    void set_import_busy(bool busy) {
        if (!busy) {
            import_progress({});
            cancel_inspection_ = false;
        }
        main_window().workspace.set_assets_busy(busy);
        for (auto const& host : windows_.secondary()) {
            if (!host->closing) {
                host->workspace.set_assets_busy(busy);
            }
        }
    }

    bool queue_file_import(EditorWindow& host, std::vector<std::filesystem::path> paths, ui::Point point) {
        bool const      viewport = host.workspace.viewport_interactive(point);
        HostScope const scope(context_host_, host.host);
        if (auto const& play = scene_runtime().viewport.play()) {
            if (viewport) {
                play->sound(paths.size() == 1 ? std::move(paths.front()) : std::filesystem::path{});
            }
            return viewport;
        }
        if (scene_runtime().viewport.simulating()) {
            host.workspace.set_status(L"Stop simulation or drop files in an Edit viewport.");
            return false;
        }
        if (viewport) {
            std::erase_if(paths, [](auto const& path) { return !assets::is_model_source(path); });
        }
        if (paths.empty()) {
            return false;
        }
        if (!viewport && !host.workspace.content_interactive(point)) {
            return false;
        }
        auto const    level = active_level_id();
        ImportRequest request{.destination = host.workspace.import_destination()};
        request.select_sources(std::move(paths));
        if (viewport && level && !scene_view().source_edit) {
            bool       surface = false;
            auto const target = placement_position(3.F, point, &surface);
            request.placement = ImportPlacement{level, target, surface};
            request.place = true;
        }
        content_imports_.push_back({host.host, std::move(request)});
        return true;
    }

    void begin_native_import(ImportRequest const& request) {
        if (auto begun = asset_import_.begin(project_.session(), project_.generation(), request)) {
            import_host_ = context_host_;
            inspecting_import_ = native_project() && request.additional_sources.empty() && assets::reviewable_import(*begun);
            if (inspecting_import_) {
                import_progress(L"Reading source and dependencies…", true);
                progress_due_ = Clock::now() + std::chrono::milliseconds(250);
                shown_progress_.reset();
            }
            set_import_busy(true);
            context_workspace().set_status((request.existing ? L"Reimporting " : L"Importing ") + begun->filename().wstring());
        }
    }

    // Bound decoded sources independently of the size of the drop. The
    // order of these slots, never worker completion order, determines IDs,
    // name collisions, history and the first diagnostic.
    void continue_import_batch() {
        auto& batch = *import_batch_;
        if (batch.current < batch.total && !cancel_batch_) {
            constexpr std::size_t width = 4;
            while (batch_reads_.size() < width && batch.current < batch.total) {
                if (batch.current != 0)
                    batch.request.source = std::move(batch.request.additional_sources[batch.current - 1]);
                ++batch.current;
                auto& slot = batch_reads_.emplace_back();
                slot.path = batch.request.source;
                try {
                    if (!assets::native_import_source_kind(slot.path))
                        throw std::invalid_argument("Unsupported source format.");
                    slot.reader.begin(project_.session(), project_.generation(), batch.request);
                } catch (std::exception const& error) {
                    slot.error = wide(error.what());
                }
            }
            import_host_ = context_host_;
            set_import_busy(true);
            import_progress(std::format(L"Reading {} of {} · {}", batch.current, batch.total, batch.request.source.filename().wstring()),
                            true);
            return;
        }
        auto summary = std::format(L"Imported {} of {} files", batch.current - batch.failed, batch.total);
        if (cancel_batch_)
            summary += L" · Canceled";
        if (batch.failed)
            summary += std::format(L" · {} failed · {}", batch.failed, batch.first_error);
        if (!batch.save_error.empty())
            summary += L" · Unsaved changes · " + batch.save_error;
        import_batch_.reset();
        cancel_batch_ = false;
        context_workspace().set_status(std::move(summary));
    }

    // Start at an idle frame boundary. Preparation has no access to the editor.
    bool start_import_write() {
        if (writer_.valid() || saving_.valid() || closed_)
            return false;
        std::erase_if(retired_reads_, [](auto const& job) { return job.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
        if (actions_.transition())
            return false;
        if (!batch_reads_.empty()) {
            if (std::ranges::any_of(batch_reads_, [](auto const& slot) { return slot.reader.pending() && !slot.reader.ready(); }))
                return false;
            if (!import_batch_ || import_batch_->generation != project_.generation()) {
                import_batch_.reset();
                batch_reads_.clear();
                set_import_busy(false);
                return false;
            }
        } else if (!resolution_ && !asset_import_.ready())
            return false;

        auto const      host = windows_.secondary(import_host_) ? import_host_ : main_document_host;
        HostScope const scope(context_host_, host);
        try {
            if (!inspecting_import_) {
                progress_due_ = Clock::now() + std::chrono::milliseconds(250);
            }
            if (resolution_) {
                inspecting_import_ = resolution_->proposal && !resolution_->approved;
            }
            if (inspecting_import_) {
                import_progress(L"Preparing import review…", true);
            } else if (resolution_ && resolution_->approved) {
                import_progress(L"Accepting reviewed changes…");
            }
            shown_progress_.reset();
            auto work = std::make_shared<ImportWork>();
            work->accepting = resolution_ && resolution_->approved;
            work->stage = project_.session().stage_import();
            work->baseline = work->stage.database();
            work->reader = std::move(asset_import_);
            asset_import_ = {};
            work->batch = std::move(batch_reads_);
            work->generation = project_.generation();
            writer_ = core::async(core::Priority::Interactive, [work, resolved = std::move(resolution_),
                                                                replace = replace_hierarchy_]() mutable {
                return write_import(work->stage, work->generation, work->reader, work->batch, std::move(resolved), replace, work->progress);
            });
            preparing_ = std::move(work);
            return true;
        } catch (std::exception const& error) {
            asset_import_.discard_ready();
            batch_reads_.clear();
            import_batch_.reset();
            resolution_.reset();
            inspecting_import_ = false;
            set_import_busy(false);
            context_workspace().set_status(wide(error.what()));
            return false;
        }
    }

    std::wstring import_detail(std::size_t slot) const {
        if (!preparing_ || !import_batch_ || slot >= preparing_->batch.size())
            return slot == 0 ? L"Applying imported assets…" : L"Saving imported assets…";
        auto const index = import_batch_->current - preparing_->batch.size() + slot + 1;
        return std::format(L"Importing {} of {} · {}", index, import_batch_->total, preparing_->batch[slot].path.filename().wstring());
    }

    void update_import_progress() {
        if (inspecting_import_ || (preparing_ && preparing_->accepting) ||
            (saving_.valid() && pending_publication_.draft && pending_publication_.draft->proposal)) {
            return;
        }
        if (!import_batch_ && Clock::now() < progress_due_)
            return;
        auto const slot = preparing_ ? preparing_->progress.load(std::memory_order_relaxed) : batch_reads_.size() + 1;
        if (shown_progress_ != slot) {
            shown_progress_ = slot;
            import_progress(import_batch_ && cancel_batch_ ? L"Finishing the current group…" : import_detail(slot),
                            import_batch_ && !cancel_batch_);
        }
    }

    void poll_import_write() {
        if (!writer_.valid() && !saving_.valid() && !inspecting_import_)
            return;
        using namespace std::chrono_literals;
        bool const inspection = inspecting_import_;
        if (inspection && cancel_inspection_) {
            // Only unpublished preparation owns this future. Like project replacement,
            // detach its private stage and retire any outstanding decoder without joining.
            asset_import_.retire(retired_reads_);
            writer_ = {};
            preparing_.reset();
            set_import_busy(false);
            context_workspace().set_status(L"Import canceled.");
        } else {
            if ((!writer_.valid() && !saving_.valid()) || actions_.transition() ||
                (writer_.valid() ? writer_.wait_for(0s) : saving_.wait_for(0s)) != std::future_status::ready) {
                update_import_progress();
                return;
            }
            finish_native_import();
        }
        if (inspection) {
            inspecting_import_ = false;
            progress_due_ = Clock::now() + 250ms;
            shown_progress_.reset();
            if (!writer_.valid() && !saving_.valid() && !save_queue_.empty()) {
                try {
                    pending_publication_ = {};
                    begin_next_save();
                    set_import_busy(true);
                } catch (std::exception const& error) {
                    save_queue_.clear();
                    context_workspace().set_status(L"Queued save failed · " + wide(error.what()));
                }
            }
        }
        if (!saving_.valid() && !writer_.valid()) {
            if (!save_queue_.empty()) {
                save_queue_.clear();
                context_workspace().set_status(L"Import interrupted. Queued documents remain unsaved.");
            }
            if (after_save_) {
                auto proceed = std::exchange(after_save_, {});
                finish_before_project_change(std::move(proceed));
            }
        }
    }

    struct PendingSave {
        scene::ProjectAuthoringSession::SaveDraft draft;
        std::optional<std::vector<DocumentKey>>   keys;
    };

    void append_save(std::optional<std::vector<DocumentKey>> keys) {
        auto predecessor = !save_queue_.empty() ? save_queue_.back().draft.ticket() : active_save_ticket_;
        save_queue_.push_back({project_.session().freeze_save(std::move(predecessor)), std::move(keys)});
    }

    void queue_save(std::optional<DocumentKey> key) {
        auto const notify = [this](std::wstring const& message) {
            // Reviewed imports use the footer for progress while the writer runs.
            if (saving_.valid() && pending_publication_.draft && pending_publication_.draft->approved) {
                import_progress(message);
            }
            context_workspace().set_status(message);
        };
        // Each command pins a catalog generation until the writer catches up.
        if (save_queue_.size() >= 16) {
            notify(L"Save queue full. Retry after the pending saves finish.");
            return;
        }
        append_save(key ? std::optional{std::vector{*key}} : std::nullopt);
        notify(key ? L"Save queued" : L"Save All queued");
    }

    void begin_next_save() {
        auto request = std::move(save_queue_.front());
        save_queue_.pop_front();
        auto ticket = request.draft.ticket();
        saving_ = project_.begin_save(std::move(request.draft), std::move(request.keys));
        active_save_ticket_ = std::move(ticket);
    }

    // Older accepted saves still own their frozen revisions. Advance the
    // baseline in order without calling any UI or render publication code.
    bool save_recovery_drafts() {
        after_save_ = {};
        while (saves_pending()) {
            try {
                if (!saving_.valid())
                    begin_next_save();
                auto saved = saving_.get();
                active_save_ticket_.reset();
                project_.session().accept_save(std::move(*saved.snapshot), saved.receipt);
            } catch (...) {
                active_save_ticket_.reset();
                save_queue_.clear();
                throw;
            }
        }
        if (native_project()) {
            if (project_.session().dirty())
                project_.session().save_all();
        } else {
            auto const path = main_window().window.select_project_destination(L"Project.tproject");
            if (path.empty())
                return false;
            project_.save_as_project(path, active_level_id());
        }
        if (project_.session().dirty())
            throw std::runtime_error("Some documents still have unsaved changes.");
        if (preferences_view_ && Workspace::preferences_dirty(*preferences_view_) && !persist_preferences())
            throw std::runtime_error("Project saved, but editor preferences could not be saved.");
        return true;
    }

    void save_without_graphics(std::wstring reason) {
        auto const owner = main_window().window.handle();
        main_window().window.set_enabled(true);
        for (;;) {
#ifdef TAJS_WITH_NATIVE_TESTS
            if (recovery_probe_) {
                recovery_probe_->prompt(project_.session(), reason);
            } else
#endif
            {
                auto message = reason + L"\n\nSave all document drafts and restart TajsEngine?\n"
                                        L"Uncommitted input and unfinished imports cannot be recovered.";
                if (!platform::confirm_native(owner, L"Graphics unavailable", message)) {
                    if (platform::confirm_native(owner, L"Exit TajsEngine", L"Exit without saving remaining changes?"))
                        return;
                    continue;
                }
            }
            try {
                if (!save_recovery_drafts())
                    continue;
#ifdef TAJS_WITH_NATIVE_TESTS
                if (recovery_probe_) {
                    recovery_probe_->saved = true;
                    return;
                }
#endif
                std::array<std::wstring, 2> args{L"--open", native_project()->path().wstring()};
                platform::launch_instance(args);
                return;
            } catch (std::exception const& error) {
                core::log(core::LogLevel::Error, "editor", error.what());
                reason = L"Save or restart failed. " + wide(error.what());
            }
        }
    }

    void publish_batch(ImportPublication const& result) {
        auto& batch = *import_batch_;
        if (batch.save_error.empty())
            batch.save_error = result.save_error;
        for (auto const& slot : batch_reads_) {
            if (slot.error.empty())
                continue;
            auto const& error = slot.error;
            ++batch.failed;
            if (batch.first_error.empty())
                batch.first_error = slot.path.filename().wstring() + L" · " + error;
            core::log_format(core::LogLevel::Warning, "assets", "Import failed for {}: {}", utf8(slot.path.wstring()), utf8(error));
        }
    }

    void publish_native_import(ImportDraft const& draft, ImportPublication const& result) {
        auto const  placed = result.placed;
        auto const& save_error = result.save_error;
        auto&       session = project_.session();
        auto        status = (draft.refreshing ? L"Reimported " : L"Imported ") + draft.source.filename().wstring();
        if (placed) {
            status += L" and placed linked instance";
        }
        if (!draft.imported.diagnostics.empty()) {
            status +=
                std::format(L" ({} warning{})", draft.imported.diagnostics.size(), draft.imported.diagnostics.size() == 1U ? L"" : L"s");
        }
        if (draft.defer_save) {
            status += L" · Unsaved edits retained. Save the reviewed group together.";
        }
        if (!save_error.empty()) {
            status += L" · Save failed: " + save_error;
        }
        auto const* imported = session.database()->find(draft.imported.asset);
        bool const  offer = !placed && imported && imported->kind() == assets::AssetKind::Scene;
        context_workspace().set_status(std::move(status), offer ? draft.imported.asset : assets::AssetId{});
    }

    void review_import(std::shared_ptr<ImportDraft> staged, HostId host) {
        auto& proposal = *staged->proposal;
        auto& session = project_.session();
        for (auto key : staged->affected) {
            if (session.database()->find(key.id) && session.dirty(key)) {
                staged->defer_save = true;
                proposal.review.rows.push_back(
                    {"dirty",
                     "Save deferred",
                     "This group includes unsaved edits. Accept updates working documents only. Save the reviewed group together.",
                     {},
                     {},
                     false,
                     true});
                break;
            }
        }
        auto view = std::shared_ptr<assets::ImportReview const>(staged->proposal, &proposal.review);
        context_workspace().show_import_review(
            std::move(view),
            [this, staged, host](std::string key, std::string value) {
                // Hierarchy replacement is already staged. Only acceptance applies it.
                if (key == "hierarchy") {
                    auto& plan = *staged->proposal;
                    auto& row = *std::ranges::find(plan.review.rows, key, &assets::ImportReviewRow::key);
                    plan.decisions[key] = value;
                    row.selected = std::move(value);
                    row.blocking = false;
                    return;
                }
                enqueue_dialog_action(
                    [this, staged, key = std::move(key), value = std::move(value)] {
                        return [this, staged, key, value] {
                            if (key == "cancel") {
                                context_workspace().set_status(L"Import canceled.");
                                return;
                            }
                            auto& plan = *staged->proposal;
                            staged->approved = key == "accept";
                            staged->reload = key == "retry" || key == "dependency";
                            if (staged->reload) {
                                if (key == "dependency" && value == "recover" && assets::is_model_source(staged->source)) {
                                    plan.options.allow_missing_textures = true;
                                }
                                plan.focus.clear();
                            } else if (!staged->approved) {
                                if (key.starts_with("map:texture:"))
                                    plan.decisions.erase("compression:" + key);
                                plan.decisions[key] = value;
                                plan.focus = key;
                            }
                            resolution_ = staged;
                            set_import_busy(true);
                        };
                    },
                    true, host);
            },
            proposal.focus, staged->refreshing,
            [this, staged, host](std::vector<std::string> keys, std::string value) {
                if (keys.empty())
                    return;
                enqueue_dialog_action(
                    [this, staged, keys = std::move(keys), value = std::move(value)] {
                        return [this, staged, keys, value] {
                            auto& plan = *staged->proposal;
                            for (auto const& key : keys)
                                plan.decisions[key] = value;
                            plan.focus = keys.front();
                            resolution_ = staged;
                            set_import_busy(true);
                        };
                    },
                    true, host);
            });
        begin_transition(host);
    }

    void finish_native_import() {
        shown_progress_.reset();
        set_import_busy(false);
        auto const      host = windows_.secondary(import_host_) ? import_host_ : main_document_host;
        HostScope const scope(context_host_, host);
        try {
            ImportPublication result;
            if (writer_.valid()) {
                auto work = std::move(preparing_);
                // Ready synchronizes ownership even if get() will rethrow.
                asset_import_ = std::move(work->reader);
                batch_reads_ = std::move(work->batch);
                result = writer_.get();
                if (project_.generation() != work->generation)
                    return;
                if (inspecting_import_ && !save_queue_.empty()) {
                    begin_next_save();
                    pending_publication_ = std::move(result);
                    set_import_busy(true);
                    return;
                }
                if (result.selected) {
                    finish_open_gestures();
                    if (project_.session().database() != work->baseline) {
                        if (++work->retries > 4) {
                            throw std::runtime_error("The project kept changing. Retry this import.");
                        }
                        // Revalidate the changed closure away from the editor,
                        // retaining the decoded source and prepared records.
                        auto current = project_.session().stage_import();
                        work->baseline = current.database();
                        work->reader = std::move(asset_import_);
                        asset_import_ = {};
                        work->batch = std::move(batch_reads_);
                        writer_ = core::async(core::Priority::Interactive,
                                              [work, current = std::move(current), result = std::move(result)]() mutable {
                                                  TAJS_PROFILE_SCOPE_CATEGORY("Import rebase", diagnostics::Category::Asset);
                                                  if (result.draft && result.draft->proposal) {
                                                      result.draft->validate_review(*current.database());
                                                  }
                                                  current.accept_import(std::move(work->stage));
                                                  work->stage = std::move(current);
                                                  return std::move(result);
                                              });
                        preparing_ = std::move(work);
                        set_import_busy(true);
                        return;
                    }
                    TAJS_PROFILE_SCOPE_CATEGORY("Import handoff", diagnostics::Category::Asset);
                    project_.session().accept_import(std::move(work->stage));
                    if (result.placed && active_level_id() == result.placement->level)
                        scene_view().document->select(result.placed);
                    publish_asset_changes(result.edited, result.selected);
                    if (native_project() && (!result.save.empty() || !save_queue_.empty())) {
                        try {
                            // Commands issued during preparation predate publication.
                            // Persist them first so Save All cannot remove a new import.
                            if (!result.save.empty()) {
                                append_save(std::move(result.save));
                            }
                            begin_next_save();
                            pending_publication_ = std::move(result);
                            if (work->accepting) {
                                import_progress(L"Saving accepted assets…");
                            }
                            set_import_busy(true);
                            return;
                        } catch (std::exception const& error) {
                            result.save_error = wide(error.what());
                        }
                    }
                }
            } else {
                result = std::move(pending_publication_);
                active_save_ticket_.reset();
                try {
                    auto [snapshot, receipt, paths] = saving_.get();
                    if (snapshot->database() != project_.session().database()) {
                        paths.reset();
                    }
                    project_.session().accept_save(std::move(*snapshot), receipt);
                    if (!save_queue_.empty()) {
                        begin_next_save();
                        pending_publication_ = std::move(result);
                        set_import_busy(true);
                        return;
                    }
                    TAJS_PROFILE_SCOPE_CATEGORY("Import refresh", diagnostics::Category::Asset);
                    list_project_scenes();
                    refresh_content_paths(std::move(paths));
                    sync_view();
                } catch (std::exception const& error) {
                    save_queue_.clear();
                    result.save_error = wide(error.what());
                    core::log(core::LogLevel::Warning, "editor", error.what());
                }
            }
            if (import_batch_) {
                publish_batch(result);
                batch_reads_.clear();
                continue_import_batch();
                return;
            }
            auto& draft = result.draft;
            if (!draft) {
                if (!result.save_error.empty()) {
                    context_workspace().set_status(L"Queued save failed · " + result.save_error);
                }
                return;
            }
            if (!result.needs_choice) {
                publish_native_import(*draft, result);
                return;
            }
            auto staged = std::make_shared<ImportDraft>(std::move(*draft));
            if (staged->proposal) {
                if (!result.save_error.empty()) {
                    context_workspace().set_status(L"Queued save failed · " + result.save_error);
                    return;
                }
                review_import(std::move(staged), host);
                return;
            }
            context_workspace().show_prompt(
                L"Reimport Scene",
                L"Preserve the current hierarchy, or replace it with the imported hierarchy. "
                L"Existing instance overrides on replaced entities will no longer apply.",
                [this, staged, host](unsigned answer) {
                    enqueue_dialog_action(
                        [this, staged, answer] {
                            return [this, staged, answer] {
                                if (answer <= 1U) {
                                    resolution_ = staged;
                                    replace_hierarchy_ = answer == 1U;
                                    set_import_busy(true);
                                }
                            };
                        },
                        true, host);
                },
                L"Preserve", L"Replace");
            begin_transition(host);
        } catch (assets::MissingTextureDependency const& error) {
            core::log_format(core::LogLevel::Warning, "assets", "Import failed: {}", error.what());
            context_workspace().set_status(wide(error.what()));
            if (!asset_import_.missing_texture_retry_available()) {
                return;
            }
            context_workspace().show_prompt(
                L"Missing textures",
                wide(error.what()) + L"\n\nImport the available geometry, materials, and textures. Missing texture slots will stay empty; "
                                     L"assign replacement textures in the materials.",
                [this, host](unsigned answer) {
                    enqueue_dialog_action(
                        [this, answer] {
                            return [this, answer] {
                                if (answer != 0U) {
                                    asset_import_.discard_retry();
                                    context_workspace().set_status(L"Import canceled.");
                                    return;
                                }
                                if (auto source = asset_import_.retry_without_missing_textures(project_.session(), project_.generation())) {
                                    import_host_ = context_host_;
                                    set_import_busy(true);
                                    context_workspace().set_status(L"Importing " + source->filename().wstring() +
                                                                   L" without missing textures");
                                }
                            };
                        },
                        true, host);
                },
                L"Import without missing textures", {});
            begin_transition(host);
        } catch (std::exception const& error) {
            batch_reads_.clear();
            import_batch_.reset();
            cancel_batch_ = false;
            core::log_format(core::LogLevel::Warning, "assets", "Import failed: {}", error.what());
            context_workspace().set_status(wide(error.what()));
        }
    }

    void change_native_assets(assets::AssetDatabase database, assets::AssetId selected,
                              std::optional<SceneDocument> authored = std::nullopt,
                              std::optional<Selection> authored_selection = std::nullopt, std::string label = {}) {
        finish_open_gestures();
        if (authored) {
            authored = authored_level_edit(*authored);
        }
        scene::SessionEdit publication;
        publication.label = std::move(label);
        if (authored) {
            publication.scene = active_level_id();
            publication.document = std::move(authored);
        }
        publication.database = std::make_shared<assets::AssetDatabase const>(std::move(database));
        auto const edited = project_.session().commit(std::move(publication));
        if (authored_selection) {
            scene_view().document->select(authored_selection->id);
        }
        publish_asset_changes(edited, selected);
    }

    void sync_edited_catalog(scene::SessionChange const& edited, assets::AssetId selected = {}, PreparedPaths paths = {}) {
        // Observe every publication, including Edit then Undo in one frame.
        if (normal_comparison_)
            normal_comparison_->observe(project_.generation(), project_.session().database().get());
        if (edited.catalog_changed || selected) {
            if (std::ranges::any_of(edited.documents, [](DocumentKey key) { return key.kind == DocumentKind::Scene; }))
                list_project_scenes();
            set_asset_catalog(selected, false, std::move(paths));
        } else if (!edited.documents.empty()) {
            auto const& database = project_.session().database();
            main_window().workspace.update_asset_payloads(database);
            for (auto& tool : windows_.secondary())
                if (!tool->closing)
                    tool->workspace.update_asset_payloads(database);
            refresh_asset_references(context_workspace().reference_target());
        }
    }

    void publish_asset_changes(scene::SessionChange const& edited, assets::AssetId selected, PreparedPaths paths = {}) {
        reconcile_views(edited);
        invalidate_scene_views(edited);
        sync_edited_catalog(edited, selected, std::move(paths));
        sync_active_document();
        main_window().workspace.set_status(L"Project assets edited");
    }

    XMFLOAT3 asset_position(scene::Bounds const& bounds, std::optional<ui::Point> drop) {
        auto const radius = .5F * XMVectorGetX(XMVector3Length(XMLoadFloat3(&bounds.max) - XMLoadFloat3(&bounds.min)));
        auto const rect = context_workspace().viewport_rect();
        auto const projection = scene_view().camera.projection(rect.height > 0 && rect.width > 0 ? rect.width / rect.height : 1.F);
        auto const fit = radius * (1.F + std::max(std::abs(XMVectorGetX(projection.r[0])), std::abs(XMVectorGetY(projection.r[1]))));
        bool       surface = false;
        auto const target = placement_position(std::max(3.F, fit), drop, &surface);
        return placement_translation(bounds, target, surface);
    }

    XMFLOAT3 placement_position(float distance, std::optional<ui::Point> drop = {}, bool* surface = nullptr) {
        auto const& camera = scene_view().camera;
        XMFLOAT3    position{};
        XMStoreFloat3(&position, XMLoadFloat3(&camera.position) + camera.forward() * distance);
        if (drop) {
            auto const rect = host_window(context_host_).workspace.viewport_rect();
            if (surface) {
                return placement_target(scene_runtime().viewport.pick_world(), camera, {drop->x - rect.x - .5F, drop->y - rect.y - .5F},
                                        {rect.width, rect.height}, distance, *surface);
            }
            XMFLOAT3 normal{};
            XMStoreFloat3(&normal, camera.forward());
            if (auto const point =
                    viewport_plane_point(camera, {drop->x - rect.x, drop->y - rect.y}, {rect.width, rect.height}, position, normal)) {
                return *point;
            }
        }
        return position;
    }

    std::optional<AssetDropIntent> viewport_asset_target(assets::AssetId asset, ui::Point point, ui::Rect bounds) {
        auto const* view = views_.find(views_.active(context_host_));
        auto const& database = *project_.session().database();
        auto const* record = database.find(asset);
        if (!view || !record || bounds.empty()) {
            return std::nullopt;
        }
        bool const  level = view->document.kind == DocumentKind::Scene;
        auto const  kind = record->kind();
        auto const& viewport = scene_runtime().viewport;
        if (level && (viewport.frame().output == Output::ShadowMap || view->scene_state->preview_camera)) {
            return std::nullopt;
        }
        if (level && (assets::has_mesh_geometry(kind) || kind == assets::AssetKind::Scene)) {
            if (view->scene_state->source_edit || asset == view->document.id) {
                return std::nullopt;
            }
            return AssetDropIntent{{.action = AssetAction::Place, .asset = asset, .viewport_drop = point},
                                   kind == assets::AssetKind::Scene ? L"Place linked Scene" : L"Place mesh"};
        }
        if (level && kind == assets::AssetKind::EnvironmentTexture) {
            return AssetDropIntent{{.action = AssetAction::SetEnvironment, .asset = asset}, L"Preview Scene environment"};
        }
        if (kind != assets::AssetKind::Material && kind != assets::AssetKind::MaterialInstance) {
            return std::nullopt;
        }
        auto const document = document_previews_.find(view->id);
        if (!level && document == document_previews_.end()) {
            return std::nullopt;
        }
        auto const&             world = level ? viewport.pick_world() : document->second->pick_world();
        auto const              camera = level ? view->scene_state->camera : document->second->camera();
        std::optional<unsigned> primitive;
        auto const entity = pick_object(world, camera, point.x - bounds.x, point.y - bounds.y, bounds.width, bounds.height, &primitive);
        if (!primitive) {
            return std::nullopt;
        }
        auto const* mesh_record = view->scene_state ? nullptr : database.find(view->document.id);
        auto const* graph = view->scene_state ? active_graph(*view) : nullptr;
        auto const* mesh = graph         ? scene::entity_mesh(*graph, database, entity)
                           : mesh_record ? mesh_record->get<assets::StaticMeshAsset>()
                                         : nullptr;
        if (!mesh || *primitive >= mesh->primitives.size()) {
            return std::nullopt;
        }
        auto const& slot = mesh->slots.at(mesh->primitives[*primitive].slot);
        if (!view->scene_state) {
            return AssetDropIntent{
                {.action = AssetAction::SetMeshSlotMaterial, .asset = view->document.id, .reference = asset, .property = slot.identifier()},
                L"Preview default material · " + wide(slot.name)};
        }
        return AssetDropIntent{
            {.action = AssetAction::AssignMaterial, .asset = asset, .reference = asset, .property = slot.identifier(), .entity = entity},
            L"Preview material · " + wide(slot.name)};
    }

    std::optional<scene::RenderWorldSnapshot> build_drag_world(DocumentView const& view, AssetEvent const& edit,
                                                               assets::AssetDatabase const& database) {
        if (edit.action == AssetAction::Place) {
            return std::get<scene::RenderWorldSnapshot>(build_asset_preview(database, edit.asset, 0, false));
        }
        if (edit.action == AssetAction::SetMaterialTexture || edit.action == AssetAction::SetMeshSlotMaterial) {
            auto candidate = database;
            scene::apply_asset_edit(candidate, {.operation = edit.action == AssetAction::SetMaterialTexture
                                                                 ? scene::AssetOperation::SetMaterialTexture
                                                                 : scene::AssetOperation::SetMeshSlotMaterial,
                                                .asset = edit.asset,
                                                .reference = edit.reference,
                                                .property = edit.property,
                                                .texture = edit.texture_binding});
            return std::get<scene::RenderWorldSnapshot>(build_asset_preview(
                candidate, view.document.id, 0, false, view.asset_state ? view.asset_state->material_preview : MaterialPreview{}));
        }
        auto graph = graph_projection(view).document;
        if (edit.action == AssetAction::SetEntityProperty && edit.value) {
            scene::apply_property_edit(graph, {.entity = edit.entity, .property = edit.property, .value = utf8(*edit.value)});
            if (scene::same_render_inputs(graph_projection(view).document, graph))
                return std::nullopt;
        } else if (edit.action == AssetAction::AssignMaterial) {
            scene::set_material_slot(graph, edit.entity, edit.property, edit.asset);
        } else if (edit.entity) {
            scene::assign_entity_environment_texture(graph, database, edit.entity, edit.asset);
        } else {
            auto const* current = scene::authored_environment(graph);
            auto        environment = current ? *current : scene::Environment{};
            environment.texture = edit.asset;
            environment.source = scene::EnvironmentSource::Texture;
            scene::set_scene_environment(graph, database, environment);
        }
        return scene_runtimes_.at(view.id).viewport.edit_preview(graph, database, view.scene_state->hidden);
    }

    void clear_drag_world(ViewId view) {
        if (auto const level = scene_runtimes_.find(view); level != scene_runtimes_.end()) {
            level->second.viewport.set_drag_world(nullptr, 0);
            level->second.viewport.invalidate_overlay();
        }
        if (auto const asset = document_previews_.find(view); asset != document_previews_.end()) {
            asset->second->set_drag_world(nullptr, 0);
        }
    }

    void reject_asset_drag_preview(std::exception const& error) {
        core::log_format(core::LogLevel::Debug, "editor", "Asset drag preview unavailable: {}", error.what());
        if (!asset_drag_scene_) {
            return;
        }
        auto const id = asset_drag_scene_->edit.view;
        asset_drag_scene_->world.reset();
        try {
            clear_drag_world(id);
        } catch (std::exception const& restore_error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not restore the asset drag preview: {}", restore_error.what());
            if (auto const level = scene_runtimes_.find(id); level != scene_runtimes_.end()) {
                level->second.viewport.invalidate_publication();
            }
        }
    }

    void update_asset_drag_preview() {
        auto const* hover = property_drag_hover_ ? &*property_drag_hover_ : asset_drag_hover_ ? &*asset_drag_hover_ : nullptr;
        auto const* view = hover ? views_.find(hover->view) : nullptr;
        bool const  active = view && views_.active(view->host) == view->id && !actions_.transition();
        auto const* level =
            active && view->document.kind == DocumentKind::Scene ? project_.session().find_scene(view->document.id) : nullptr;
        auto const& database = project_.session().database();
        auto const  key = [](AssetEvent const& edit) {
            return std::tie(edit.view, edit.action, edit.asset, edit.reference, edit.entity, edit.property, edit.value,
                            edit.texture_binding);
        };
        auto const document = level ? level->document : nullptr;
        bool const same = active && hover && asset_drag_scene_ && key(asset_drag_scene_->edit) == key(*hover) &&
                          asset_drag_scene_->catalog == database && asset_drag_scene_->level == document;
        try {
            if (!same) {
                auto previous = std::exchange(asset_drag_scene_, std::nullopt);
                if (previous && (!active || previous->edit.view != view->id)) {
                    clear_drag_world(previous->edit.view);
                }
                if (!active || !hover) {
                    return;
                }
                asset_drag_scene_.emplace(
                    AssetDragScene{.edit = *hover, .catalog = database, .level = document, .revision = ++asset_drag_revision_});
                asset_drag_scene_->world = build_drag_world(*view, asset_drag_scene_->edit, *database);
                if (previous && previous->edit.view == view->id && previous->world &&
                    (!asset_drag_scene_->world || hover->action == AssetAction::Place)) {
                    clear_drag_world(view->id);
                }
            }
            if (level && hover && asset_drag_scene_ && asset_drag_scene_->world) {
                auto& preview = *asset_drag_scene_;
                auto& viewport = scene_runtimes_.at(view->id).viewport;
                if (preview.edit.action == AssetAction::Place) {
                    if (!same || preview.edit.viewport_drop != hover->viewport_drop) {
                        preview.edit.viewport_drop = hover->viewport_drop;
                        viewport.invalidate_overlay();
                    }
                } else {
                    viewport.set_drag_world(&*preview.world, preview.revision);
                }
            }
        } catch (std::exception const& error) {
            reject_asset_drag_preview(error);
        }
    }

    static int graph_entity_index(scene::EntityWorld const& graph, scene::EntityId entity) {
        auto const item = graph.index(entity);
        return item ? static_cast<int>(*item) : no_selection;
    }

    struct GraphEdit {
        assets::AssetDatabase const&         original;
        std::optional<assets::AssetDatabase> staged{};
        std::string                          label{};

        assets::AssetDatabase const& read() const { return staged ? *staged : original; }
        assets::AssetDatabase& write() {
            if (!staged) {
                staged.emplace(original);
            }
            return *staged;
        }
    };

    template <typename Mutate> bool edit_graph(DocumentView const& view, Mutate mutate) {
        finish_open_gestures();
        auto const catalog = project_.session().database();
        GraphEdit  assets{*catalog};
        auto       level = level_document();
        if (auto const selection = mutate(level, assets)) {
            if (auto const target = source_edit_target(&view)) {
                if (auto source = source_context_draft(view, level)) {
                    publish_source_edit(target->id, std::move(*source), std::move(assets.write()));
                }
            } else if (assets.staged) {
                change_native_assets(std::move(*assets.staged), {}, std::move(level), Selection{*selection}, std::move(assets.label));
            } else {
                change(level, {*selection}, std::move(assets.label));
            }
            return true;
        }
        return false;
    }

    scene::EntityWorld const* active_graph(DocumentView const& view) const {
        return view.scene_state ? &graph_projection(view).resolved.graph : nullptr;
    }

    void sync_graph_selection(SceneDocumentState const& document) {
        for (auto const& view : views_.ordered()) {
            if (!view.scene_state || view.scene_state->document.get() != &document) {
                continue;
            }
            if (auto runtime = scene_runtimes_.find(view.id); runtime != scene_runtimes_.end()) {
                runtime->second.viewport.invalidate_overlay();
            }
            if (views_.active(view.host) == view.id) {
                HostScope const scope(context_host_, view.host);
                // Queue pending text against the inspector's previous entity before its controls are rebuilt.
                context_workspace().commit_pending_input();
                for (auto const& tool : windows_.secondary()) {
                    if (!tool->closing && tool->panel == DockPanel::Details && panel_source(*tool) == view.host) {
                        tool->workspace.commit_pending_input();
                    }
                }
                sync_inspector();
            }
        }
    }

    void duplicate_graph_entity(DocumentView const& view, scene::EntityId entity, std::span<scene::EntityId const> group) {
        finish_open_gestures();
        auto const& projection = graph_projection(view);
        if (projection.source_edit) {
            auto const id = projection.source_edit->source;
            auto       catalog = *project_.session().database();
            auto       source = catalog.find(id)->get<assets::SceneAsset>()->graph;
            scene::duplicate_entity(source, local_source_entity(projection, entity));
            publish_source_edit(id, std::move(source), std::move(catalog));
            return;
        }
        if (!projection.source->contains(entity)) {
            throw std::invalid_argument("Edit Source or Detach the Scene before duplicating an inherited entity.");
        }
        scene::EntityId      duplicated = 0;
        scene::SessionChange changed;
        if (view.document.kind == DocumentKind::Scene) {
            auto authored = *projection.level;
            if (group.empty()) {
                duplicated = scene::duplicate_entity(authored, entity);
            } else {
                for (auto id : group) {
                    auto parent = authored.get<scene::ParentComponent>(id).entity;
                    while (parent && !std::ranges::contains(group, parent)) {
                        parent = authored.get<scene::ParentComponent>(parent).entity;
                    }
                    if (!parent) {
                        duplicated = scene::duplicate_entity(authored, id);
                    }
                }
            }
            changed =
                project_.session().commit({.scene = view.document.id, .document = std::move(authored), .label = "Duplicate selection"});
        }
        view.scene_state->document->select(duplicated);
        publish_asset_changes(changed, {});
        context_workspace().reveal_selection();
        context_workspace().set_status(L"Entity duplicated.");
    }

    void dispatch_graph_view(Event const& event) {
        auto const* view = views_.find(views_.active(context_host_));
        auto const* graph = view ? active_graph(*view) : nullptr;
        if (!graph) {
            return;
        }
        auto&       state = *view->scene_state;
        auto const  entity = event.entity ? event.entity : state.document->primary();
        auto const  index = graph_entity_index(*graph, entity);
        auto const* authored = authored_graph(*view);
        auto const& projection = graph_projection(*view);
        if (event.action != Action::SelectObject && !event.entities.empty() &&
            !std::ranges::equal(event.entities, state.document->selection().items())) {
            throw std::invalid_argument("The selection changed. Choose the entities again.");
        }
        switch (event.action) {
            case Action::SelectObject:
                if (!event.entity ||
                    (index != no_selection && std::ranges::all_of(event.entities, [graph](auto id) { return graph->contains(id); }))) {
                    state.document->select(event.entity, event.selection_change, event.entities);
                    sync_graph_selection(*state.document);
                    context_workspace().reveal_selection();
                }
                break;
            case Action::DuplicateObject:
                if (index != no_selection) {
                    duplicate_graph_entity(*view, entity, event.entities);
                }
                break;
            case Action::RenameObject:
                if (index != no_selection) {
                    state.document->select(entity);
                    sync_graph_selection(*state.document);
                    context_workspace().reveal_selection();
                    context_workspace().rename_selection();
                }
                break;
            case Action::ChooseParent:
                if (index != no_selection) {
                    if (projection.source_edit) {
                        static_cast<void>(local_source_entity(projection, entity));
                    } else if (!authored || !authored->contains(entity)) {
                        throw std::invalid_argument("Edit Source or Detach the Scene before reparenting an inherited entity.");
                    }
                    context_workspace().show_parent_menu(*graph, index);
                }
                break;
            case Action::SetParent:
            case Action::DeleteObject:
                if (index != no_selection) {
                    if (projection.source_edit && event.action == Action::DeleteObject) {
                        auto const id = projection.source_edit->source;
                        auto       catalog = *project_.session().database();
                        auto       source = catalog.find(id)->get<assets::SceneAsset>()->graph;
                        auto const local = local_source_entity(projection, entity);
                        scene::remove_entity(source, local);
                        publish_source_edit(id, std::move(source), std::move(catalog));
                        break;
                    }
                    if (projection.source_edit) {
                        static_cast<void>(local_source_entity(projection, entity));
                    } else if (!authored || !authored->contains(entity)) {
                        throw std::invalid_argument("Edit Source or Detach the Scene before deleting or reparenting an inherited entity.");
                    }
                    edit_graph(*view, [&](auto& draft, GraphEdit& assets) -> std::optional<scene::EntityId> {
                        if (event.action == Action::DeleteObject) {
                            assets.label = "Delete selection";
                            auto const remove = [&](scene::EntityId id) {
                                if (auto const* mesh = scene::geometry_component(draft, id); mesh && mesh->terrain_region) {
                                    scene::unlink_terrain_region(draft, assets.write(), id);
                                }
                                scene::remove_entity(draft, id);
                            };
                            if (event.entities.empty()) {
                                remove(entity);
                            } else {
                                for (auto id : event.entities) {
                                    remove(id);
                                }
                            }
                            return graph_entity_index(draft, state.document->primary()) == no_selection ? scene::EntityId{}
                                                                                                        : state.document->primary();
                        }
                        // The source Scene's root is mounted at the placement in this viewport.
                        auto const parent =
                            projection.source_edit && !event.target_entity ? projection.source_edit->placement : event.target_entity;
                        if (draft.template get<scene::ParentComponent>(entity).entity == parent) {
                            return std::nullopt;
                        }
                        assets.label = "Reparent entity";
                        scene::reparent(draft, entity, parent);
                        return entity;
                    });
                }
                break;
            case Action::ToggleObjectVisibility:
            case Action::ShowAllObjects: {
                auto hidden = state.hidden;
                if (event.action == Action::ShowAllObjects) {
                    hidden.clear();
                } else if (index == no_selection) {
                    return;
                } else if (!event.entities.empty()) {
                    auto const mask = hidden_graph_entities(*graph, hidden);
                    bool const show = !mask.empty() && mask[static_cast<std::size_t>(index)] != 0U;
                    for (auto id : event.entities) {
                        if (show) {
                            hidden.erase(id);
                        } else {
                            hidden.insert(id);
                        }
                    }
                } else if (!hidden.erase(entity)) {
                    auto const visibility = hidden_graph_entities(*graph, hidden);
                    if (!visibility.empty() && visibility[static_cast<std::size_t>(index)] != 0U) {
                        context_workspace().set_status(L"Show the parent to reveal this entity.");
                        return;
                    }
                    hidden.insert(entity);
                }
                if (view->document.kind == DocumentKind::Scene) {
                    change_viewport_visibility(std::move(hidden));
                } else {
                    state.hidden = std::move(hidden);
                    sync_outliner();
                }
                break;
            }
            default:
                break;
        }
    }

    bool pause_displayed_sky_clock(ViewId view, scene::EntityWorld& graph, scene::EntityId entity) {
        auto const runtime = scene_runtimes_.find(view);
        if (runtime == scene_runtimes_.end()) {
            return false;
        }
        auto const* displayed = runtime->second.viewport.displayed_sky_clock(entity);
        auto const* environment = graph.try_get<scene::Environment>(entity);
        if (!displayed || !environment || !environment->sky_clock || !environment->sky_clock->playing) {
            return false;
        }
        graph.patch<scene::Environment>(entity, [&](auto& value) {
            value.sky_clock->date = displayed->date;
            value.sky_clock->hours = displayed->hours;
            value.sky_clock->playing = false;
        });
        return true;
    }

    void dispatch_graph_edit(AssetEvent const& event) {
        auto const* view = views_.find(views_.active(context_host_));
        if (!view || !view->scene_state) {
            throw std::invalid_argument("Open a Scene for this command.");
        }
        bool const level = view->document.kind == DocumentKind::Scene;
        auto const selection = view->scene_state->document->primary();
        auto const value = event.value ? std::optional(utf8(*event.value)) : std::nullopt;
        using enum AssetAction;
        bool const changed = edit_graph(*view, [&](auto& graph, GraphEdit& assets) -> std::optional<scene::EntityId> {
            switch (event.action) {
                case TerrainAnchor:
                    assets.label = "Set terrain anchor";
                    scene::set_terrain_anchor(graph, assets.read(), event.entity, event.terrain_target);
                    return event.entity;
                case AddTerrainRegion:
                    assets.label = "Add terrain region";
                    return scene::add_terrain_region(graph, assets.write(), event.entity, event.region_dx, event.region_dz);
                case MoveTerrainRegion:
                    assets.label = "Move terrain region";
                    scene::move_terrain_region(graph, assets.write(), event.entity, event.region_dx, event.region_dz);
                    return event.entity;
                case CopyAnimation: {
                    assets.label = "Duplicate animation";
                    auto        player = graph.template get<scene::AnimationPlayerComponent>(event.entity);
                    auto const* source = assets.read().find(player.source);
                    if (!source || player.source != event.asset) {
                        throw std::invalid_argument("Select the animation player again.");
                    }
                    auto const name = source->name + " (Editable)";
                    player.source = assets.write().duplicate(player.source, name);
                    graph.set(event.entity, player);
                    return event.entity;
                }
                case SetEntityProperty:
                    assets.label = event.property == "name" ? "Rename entity" : "Edit entity property";
                    if (level && event.property == "environment.clock.playing" && value == "false" &&
                        pause_displayed_sky_clock(view->id, graph, event.entity)) {
                        return selection;
                    }
                    return scene::apply_property_edit(graph, {.entity = event.entity, .property = event.property, .value = value})
                               ? std::optional(selection)
                               : std::nullopt;
                case SetComponentValues:
                    assets.label = "Edit component values";
                    scene::set_component_values(graph, event.entity, event.property, event.component_values.get());
                    return event.entity;
                case AddComponent:
                case RemoveComponent:
                case MakeActive:
                    assets.label = event.action == AddComponent      ? "Add component"
                                   : event.action == RemoveComponent ? "Remove component"
                                                                     : "Set active component";
                    if (event.action == RemoveComponent && (event.property == "terrain" || event.property == "static-mesh") &&
                        scene::terrain_data(graph, assets.read(), event.entity)) {
                        if (scene::geometry_component(graph, event.entity)->terrain_region) {
                            scene::unlink_terrain_region(graph, assets.write(), event.entity);
                        }
                        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(graph)>, SceneDocument>) {
                            std::erase_if(graph.foliage, [&](auto const& instance) { return instance.terrain == event.entity; });
                        }
                    }
                    scene::edit_entity_component(graph, event.entity,
                                                 event.action == AddComponent      ? scene::ComponentOperation::Attach
                                                 : event.action == RemoveComponent ? scene::ComponentOperation::Remove
                                                                                   : scene::ComponentOperation::Activate,
                                                 event.property, event.reference,
                                                 event.value ? std::filesystem::path(*event.value) : std::filesystem::path{});
                    return event.entity;
                case CreateEntity: {
                    assets.label = "Create entity";
                    auto const descriptor =
                        std::ranges::find(scene::entity_template_descriptors, event.property, &scene::EntityTemplateDescriptor::key);
                    if (descriptor == scene::entity_template_descriptors.end()) {
                        throw std::invalid_argument("Unknown entity creation template.");
                    }
                    if (event.entity && !graph.contains(event.entity)) {
                        throw std::invalid_argument("The parent entity is no longer available.");
                    }
                    auto       position = level && !event.entity && !view->scene_state->source_edit ? placement_position(5.0F) : XMFLOAT3{};
                    auto const kind = descriptor->kind;
                    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(graph)>, SceneDocument>) {
                        if (kind == scene::EntityTemplate::Environment && graph.active_environment && !view->scene_state->source_edit) {
                            return graph.active_environment;
                        }
                    }
                    if (level && !event.entity &&
                        (descriptor->primitive || kind == scene::EntityTemplate::Group || kind == scene::EntityTemplate::Terrain)) {
                        position.y = std::max(descriptor->ground_clearance_m, position.y);
                    }
                    auto const created = scene::create_entity(graph, assets.write(), kind, position);
                    if (event.entity) {
                        graph.template set<scene::ParentComponent>(created, {event.entity});
                    }
                    return created;
                }
                case AssignMesh:
                    assets.label = "Assign mesh";
                    return scene::assign_entity_mesh(graph, assets.read(), event.entity, event.reference) ? std::optional(event.entity)
                                                                                                          : std::nullopt;
                case SetEnvironment:
                    assets.label = "Set environment texture";
                    return scene::assign_entity_environment_texture(graph, assets.read(), event.entity, event.asset)
                               ? std::optional(event.entity)
                               : std::nullopt;
                case Place: {
                    assets.label = "Place asset";
                    auto const owner = view->scene_state->source_edit ? view->scene_state->source_edit->source : view->document.id;
                    if (event.asset == owner) {
                        throw std::invalid_argument("A Scene cannot be placed inside itself.");
                    }
                    XMFLOAT3 position{};
                    if (level && !view->scene_state->source_edit) {
                        auto const preview =
                            std::get<scene::RenderWorldSnapshot>(build_asset_preview(assets.read(), event.asset, 0, false));
                        position = asset_position(preview.bounds, event.viewport_drop);
                    }
                    return scene::place_asset(graph, assets.read(), event.asset, position);
                }
                case ApplyMaterialVariant:
                    assets.label = "Apply material variant";
                    return scene::apply_material_variant(graph, assets.read(), event.entity, event.property) ? std::optional(event.entity)
                                                                                                             : std::nullopt;
                case AssignMaterial:
                case CreateSlotInstance: {
                    assets.label = event.action == AssignMaterial ? "Assign material" : "Create and assign material instance";
                    auto const result =
                        scene::apply_asset_edit(graph, assets.write(),
                                                {.operation = event.action == AssignMaterial ? scene::AssetOperation::AssignMaterial
                                                                                             : scene::AssetOperation::CreateSlotInstance,
                                                 .asset = event.asset,
                                                 .reference = event.reference,
                                                 .property = event.property,
                                                 .value = value,
                                                 .entity = event.entity});
                    return result.changed ? std::optional(selection) : std::nullopt;
                }
                default:
                    throw std::logic_error("Unexpected graph authoring command.");
            }
        });
        if (changed && (event.action == AddComponent || event.action == CreateEntity || event.action == Place)) {
            auto& state = *view->scene_state;
            state.focus_component = event.action == AddComponent ? event.property : std::string{};
            sync_graph_selection(*state.document);
            context_workspace().reveal_selection();
        }
    }

    void edit_scene_instance(AssetEvent const& event) {
        auto const* view = views_.find(views_.active(context_host_));
        if (!view || !view->scene_state) {
            throw std::invalid_argument("Open a Scene for this command.");
        }
        auto const  entity = event.entity ? event.entity : view->scene_state->document->primary();
        auto const& projection = graph_projection(*view);
        if (projection.source_edit) {
            throw std::invalid_argument("Exit source editing to change the containing Scene's links or overrides.");
        }
        auto const instance = scene::scene_instance(*projection.source, projection.resolved, entity);
        if (!instance) {
            throw std::invalid_argument("Select a linked Scene instance or one of its children.");
        }
        auto&                session = project_.session();
        scene::SessionChange changed;
        if (event.action == AssetAction::DetachSceneInstance) {
            changed = session.detach_scene(view->document.id, instance);
            view->scene_state->document->select(instance);
        } else {
            auto       graph = *projection.level;
            bool const repair = event.action == AssetAction::RepairSceneMember;
            if (repair) {
                if (event.missing_member.entity != instance)
                    throw std::invalid_argument("Select the placement that owns the missing member.");
                scene::repair_scene_member(graph, *session.database(), event.missing_member, event.replacement_member);
            } else if (!scene::revert_scene_overrides(graph, *session.database(), entity, event.property)) {
                return;
            }
            auto const* label = !repair                    ? "Revert Scene overrides"
                                : event.replacement_member ? "Repair linked Scene member"
                                                           : "Discard missing member edits";
            changed = session.commit({.scene = view->document.id, .document = std::move(graph), .label = label});
        }
        publish_asset_changes(changed, {});
        context_workspace().set_status(event.action == AssetAction::DetachSceneInstance ? L"Scene made independent."
                                       : event.action == AssetAction::RepairSceneMember
                                           ? (event.replacement_member ? L"Linked member repaired." : L"Missing member edits discarded.")
                                           : L"Scene overrides reverted.");
    }

    void export_terrain(AssetEvent const& event) {
        bool const weights = event.action == AssetAction::ExportTerrainPaintWeights;
        auto const path = context_window().select_exr_destination(weights ? L"Paint weights.exr" : L"Heightmap.exr");
        if (path.empty()) {
            return;
        }
        if (CompareStringOrdinal(path.extension().c_str(), -1, L".exr", -1, TRUE) != CSTR_EQUAL) {
            throw std::invalid_argument("Choose an .exr file.");
        }
        auto const& database = *project_.session().database();
        auto const  layer = event.property == "1" ? 1U : 0U;
        if (event.entity) {
            auto const* view = views_.find(views_.active(context_host_));
            auto const* graph = view ? active_graph(*view) : nullptr;
            auto const  data = graph ? scene::terrain_data(*graph, database, event.entity) : nullptr;
            if (!data) {
                throw std::invalid_argument("Select a terrain to export.");
            }
            if (weights) {
                scene::export_terrain_paint_weights(*data, path, layer);
            } else {
                scene::export_terrain_heightmap(*data, path);
            }
        } else if (weights) {
            scene::export_terrain_paint_weights(database, event.asset, path, layer);
        } else {
            scene::export_terrain_heightmap(database, event.asset, path);
        }
        context_workspace().set_status(L"Exported " + path.filename().wstring());
    }

    void dispatch_native_asset(AssetEvent const& event) {
        using enum AssetAction;
        if (actions_.transition()) {
            return;
        }
        finish_open_gestures();
        switch (event.action) {
            case SetNavigation:
            case PreviewNavigation:
            case BakeNavigation:
            case CancelNavigation:
            case ExcludeNavigationSelection:
            case MoveNavigationExclusion:
            case RemoveNavigationExclusion: {
                auto const* view = views_.find(views_.active(context_host_));
                if (!view || view->document.kind != DocumentKind::Scene || view->scene_state->source_edit)
                    throw std::invalid_argument("Open a Scene outside source editing to author navigation.");
                if (event.action == CancelNavigation) {
                    if (navigation_job_ && navigation_job_->inputs.view == view->id) {
                        navigation_job_->cancel();
                        sync_navigation(context_workspace(), true);
                    }
                    break;
                }
                if (event.action == PreviewNavigation || event.action == BakeNavigation) {
                    begin_navigation_job(*view, event.action == BakeNavigation);
                    break;
                }
                auto document = *graph_projection(*view).level;
                if (event.action == SetNavigation) {
                    if (!document.navigation) {
                        document.navigation.emplace(scene::NavigationSettings{.bounds = {{-10, -5, -10}, {10, 10, 10}}});
                    }
                    auto& settings = *document.navigation;
                    if (event.property == "selection") {
                        settings.bounds = navigation_selection_volume(.25F);
                    } else if ((event.property == "x" || event.property == "y" || event.property == "z") && event.value) {
                        auto const axis = event.property == "x" ? &XMFLOAT3::x : event.property == "y" ? &XMFLOAT3::y : &XMFLOAT3::z;
                        std::wistringstream input(*event.value);
                        if (!(input >> settings.bounds.min.*axis >> settings.bounds.max.*axis) || (input >> std::ws && !input.eof())) {
                            throw std::invalid_argument("Enter the minimum and maximum in metres.");
                        }
                    } else if (event.value) {
                        auto const text = utf8(*event.value);
                        auto const value =
                            event.property == "slope" ? scene::parse_finite_number(text) : scene::parse_distance_meters(text);
                        if (event.property == "cell") {
                            settings.cell_m = value;
                        } else if (event.property == "height") {
                            settings.agent_height_m = value;
                        } else if (event.property == "radius") {
                            settings.agent_radius_m = value;
                        } else if (event.property == "step") {
                            settings.step_m = value;
                        } else if (event.property == "slope") {
                            settings.slope_degrees = value;
                        }
                    }
                } else if (!document.navigation) {
                    throw std::invalid_argument("Set navigation bounds first.");
                } else if (event.action == ExcludeNavigationSelection) {
                    document.navigation->exclusions.push_back(navigation_selection_volume(.01F));
                } else if (event.action == MoveNavigationExclusion && event.entity < document.navigation->exclusions.size()) {
                    auto& volume = document.navigation->exclusions[event.entity];
                    if (event.value) {
                        std::wistringstream input(*event.value);
                        auto& [min, max] = volume;
                        if (!(input >> min.x >> min.y >> min.z >> max.x >> max.y >> max.z) || (input >> std::ws && !input.eof())) {
                            throw std::invalid_argument("Enter the lower XYZ corner followed by the upper XYZ corner, in metres.");
                        }
                    } else {
                        volume = navigation_selection_volume(.01F);
                    }
                } else if (event.action == RemoveNavigationExclusion && event.entity < document.navigation->exclusions.size()) {
                    auto& exclusions = document.navigation->exclusions;
                    exclusions.erase(exclusions.begin() + static_cast<std::ptrdiff_t>(event.entity));
                }
                scene::validate_navigation_settings(*document.navigation);
                auto const edited = project_.session().commit({.scene = view->document.id, .document = std::move(document)});
                scene_runtime().navigation.document.reset();
                invalidate_scene_views(edited);
                sync_active_document();
                context_workspace().set_status(L"Navigation settings edited. Preview or bake the updated area.");
                break;
            }
            case EditSourceInContext:
            case ExitSourceContext: {
                auto const* view = views_.find(views_.active(context_host_));
                if (!view || view->document.kind != DocumentKind::Scene) {
                    return;
                }
                auto& state = *view->scene_state;
                if (event.action == EditSourceInContext) {
                    auto const& projection = graph_projection(*view);
                    auto const  instance = scene::scene_instance(*projection.source, projection.resolved, event.entity);
                    auto const* link = projection.source->try_get<scene::LinkedSceneInstance>(instance);
                    if (!link || !project_.session().database()->find(link->source)) {
                        throw std::invalid_argument("Choose a linked Scene with an available source.");
                    }
                    state.source_edit = SourceEditContext{link->source, instance};
                    state.document->select(event.entity);
                    state.terrain_sculpt = false;
                } else {
                    state.source_edit.reset();
                }
                scene_runtime().viewport.invalidate_publication();
                sync_active_document();
                break;
            }
            case EditAnimationKey: {
                if (!event.animation_key || !event.value) {
                    throw std::invalid_argument("Select an animation key and enter a value.");
                }
                auto const& player = level_document().get<scene::AnimationPlayerComponent>(event.entity);
                if (player.source != event.asset || player.clip != event.animation_key->clip) {
                    throw std::invalid_argument("Select the animation key again.");
                }
                auto database = *project_.session().database();
                if (assets::edit_animation_key(database, event.asset, *event.animation_key,
                                               scene::parse_finite_number(utf8(*event.value)))) {
                    auto const& key = *event.animation_key;
                    auto const  time =
                        database.find(event.asset)->get<assets::AnimationSetAsset>()->clips[key.clip].tracks[key.track].times[key.key];
                    finish_open_gestures();
                    auto const edited =
                        project_.session().commit({.database = std::make_shared<assets::AssetDatabase const>(std::move(database)),
                                                   .inline_host = edit_target(views_.find(views_.active(context_host_))),
                                                   .label = "Edit animation key"});
                    publish_asset_changes(edited, {});
                    scene_view().editor_world()->seek(event.entity, time);
                }
                break;
            }
            case ControlPreview: {
                auto const* view = views_.find(views_.active(context_host_));
                if (!view || !view->scene_state) {
                    throw std::invalid_argument("Open a Scene to control previews.");
                }
                auto& preview = *scene_view().editor_world();
                using enum PreviewCommand;
                switch (event.preview) {
                    case PlayClip:
                    case PauseClip:
                        preview.play(event.entity, event.preview == PlayClip);
                        break;
                    case SeekClip:
                        if (!event.value) {
                            throw std::invalid_argument("Enter a preview time.");
                        }
                        preview.seek(event.entity, scene::parse_finite_number(utf8(*event.value)));
                        break;
                    case ResetClip:
                        preview.reset_pose(event.entity, level_document().get<scene::AnimationPlayerComponent>(event.entity));
                        break;
                    case PlaySky:
                    case PauseSky:
                        preview.play_sky(event.preview == PlaySky);
                        break;
                    case PlayParticles:
                    case PauseParticles:
                        preview.play_particles(event.preview == PlayParticles);
                        break;
                    case Freeze:
                    case Resume:
                        preview.freeze(event.preview == Freeze);
                        break;
                    case Reset:
                        preview.reset(level_document());
                        break;
                }
                context_workspace().set_status(preview.frozen()    ? L"Scene previews frozen."
                                               : preview.playing() ? L"Scene previews playing."
                                                                   : L"Scene previews paused.");
                break;
            }
            case RevertSceneOverrides:
            case DetachSceneInstance:
            case RepairSceneMember:
                edit_scene_instance(event);
                break;
            case TerrainAnchor:
            case AddTerrainRegion:
            case MoveTerrainRegion:
            case CopyAnimation:
            case SetEntityProperty:
            case SetComponentValues:
            case AddComponent:
            case RemoveComponent:
            case MakeActive:
            case CreateEntity:
            case AssignMesh:
            case Place:
            case AssignMaterial:
            case ApplyMaterialVariant:
            case CreateSlotInstance:
                dispatch_graph_edit(event);
                break;
            case ViewFromCamera:
                set_camera_preview(event.entity);
                break;
            case AlignCameraToView:
                align_camera_to_viewport(event.entity);
                break;
            case Import:
                choose_native_import(ImportRequest{.source = event.path, .destination = event.destination});
                break;
            case CreateScene:
                new_level(event.destination);
                break;
            case ImportTerrainHeightmap:
            case ImportTerrainPaintWeights: {
                auto next = event;
                if (!next.value) {
                    auto const source = context_window().select_heightmap();
                    if (source.empty()) {
                        break;
                    }
                    next.value = source.wstring();
                }
                apply_native_asset_edit(next);
                break;
            }
            case ExportTerrainHeightmap:
            case ExportTerrainPaintWeights:
                export_terrain(event);
                break;
            case SaveTerrainAsset: {
                auto const* view = views_.find(views_.active(context_host_));
                auto const* graph = view ? active_graph(*view) : nullptr;
                if (!graph || !event.value) {
                    throw std::invalid_argument("Select a terrain and choose a name for the asset.");
                }
                auto       database = *project_.session().database();
                auto const folder = !event.destination.empty() && native_project()
                                        ? native_project()->asset_store().asset_folder(event.destination)
                                        : std::filesystem::path{};
                auto const saved = scene::save_terrain_asset(*graph, database, event.entity, utf8(*event.value), folder);
                change_native_assets(std::move(database), saved);
                break;
            }
            case BakeTerrainMesh:
            case SetTerrainPaintMaterial:
                apply_native_asset_edit(event);
                break;
            case RelocateScene:
            case DuplicateScene:
            case SetStartupScene:
            case DeleteScene:
                edit_level_file(event);
                break;
            case BrowseRefresh:
            case BrowseOpen:
            case BrowseCreateFolder:
            case BrowseRename:
            case BrowseDuplicate:
            case BrowseDelete:
            case BrowseMove:
                edit_content_file(event);
                break;
            case FindReferences:
                refresh_asset_references(event.asset, true);
                break;
            case NavigateReference:
                if (event.project_reference) {
                    navigate_project_reference(*event.project_reference);
                }
                break;
            case Reimport:
            case Relink:
                reimport_native_asset(event);
                break;
            case SetEnvironment: {
                if (event.entity) {
                    dispatch_graph_edit(event);
                    break;
                }
                auto const* current = scene::authored_environment(level_document());
                auto        environment = current ? *current : scene::Environment{};
                environment.texture = event.asset;
                environment.source = scene::EnvironmentSource::Texture;
                change_environment(environment);
                break;
            }
            default:
                apply_native_asset_edit(event);
                break;
        }
    }

    void choose_native_import(ImportRequest request) {
        if (import_pending() || actions_.transition()) {
            return;
        }
        if (!request.existing && native_project() && request.destination.empty()) {
            request.destination = native_project()->asset_store().asset_folder_path({});
        }
        if (!request.placement && active_level_id() && !scene_view().source_edit) {
            request.placement = ImportPlacement{active_level_id(), placement_position(3.F)};
        }
        auto const host = context_host_;
        context_workspace().show_import(
            std::move(request),
            [this](ImportRequest const& draft) {
                if (draft.additional_sources.empty() && (draft.source.empty() || !assets::native_import_source_kind(draft.source))) {
                    throw std::invalid_argument("Choose a supported model or image source file.");
                }
                if (draft.additional_sources.empty() && !std::filesystem::is_regular_file(draft.source))
                    throw std::invalid_argument(draft.existing && !draft.relink ? "Source unavailable. Choose Reimport from File…"
                                                                                : "Choose an existing source file.");
                if (!draft.existing && native_project()) {
                    auto const& store = native_project()->asset_store();
                    static_cast<void>(store.asset_folder(draft.destination));
                }
            },
            [this, host](std::optional<ImportRequest> response) {
                enqueue_dialog_action(
                    [&] {
                        return [this, response = std::move(response)]() mutable {
                            if (response && !response->additional_sources.empty()) {
                                auto const count = response->additional_sources.size() + 1U;
                                import_batch_.emplace(
                                    ImportBatch{.generation = project_.generation(), .request = std::move(*response), .total = count});
                                continue_import_batch();
                            } else if (response) {
                                begin_native_import(*response);
                            } else {
                                context_workspace().set_status(L"Import canceled.");
                            }
                        };
                    },
                    true, host);
            });
        begin_transition(host);
    }

    void edit_level_file(AssetEvent const& event) {
        require_no_pending_saves();
        if (!native_project()) {
            throw std::invalid_argument("Open a project to organize Scenes.");
        }
        namespace fs = std::filesystem;
        auto const level = std::ranges::find_if(project_.scenes(), [&](auto const& entry) { return entry.metadata.id == event.asset; });
        if (level == project_.scenes().end() || level->metadata.revision == 0ULL) {
            throw std::invalid_argument("Save the Scene before changing its file.");
        }
        if (event.action == AssetAction::SetStartupScene) {
            bool const clear = event.property == "clear";
            project_.session().set_startup_scene(clear ? assets::AssetId{} : event.asset);
            refresh_content_paths();
            sync_view();
            context_workspace().set_status(clear ? L"Save Project Settings to start in Overview."
                                                 : L"Startup Scene changed. Save Project Settings to apply.");
            return;
        }
        if (event.action == AssetAction::DeleteScene) {
            project_.session().delete_scene(event.asset, event.reference);
            erase_document_views({DocumentKind::Scene, event.asset});
        } else {
            auto const&                source = level->path;
            std::filesystem::path      destination;
            std::optional<std::string> name;
            if (!event.destination.empty() || event.property == "folder") {
                auto const folder = event.destination.empty() ? fs::path(event.value.value_or(L"")) : event.destination;
                auto const checked = native_project()->checked_content_path(folder);
                if (!native_project()->has_folder(checked)) {
                    throw std::invalid_argument("Choose an existing project folder.");
                }
                destination = checked / source.filename();
            } else {
                auto filename = scene::content_file_name(event.value);
                if (!scene::is_native_scene(filename)) {
                    filename += source.extension();
                }
                destination = source.parent_path() / filename;
                name = utf8(filename.stem().wstring());
            }
            bool const duplicate = event.action == AssetAction::DuplicateScene;
            if (duplicate || destination != source || (name && *name != level->metadata.name)) {
                static_cast<void>(project_.session().relocate_scene(event.asset, destination, std::move(name), duplicate));
                if (!duplicate) {
                    remap_content_paths(source, destination);
                }
            }
        }
        list_project_scenes();
        set_asset_catalog();
        sync_active_document();
    }

    void sync_project_content(scene::SessionChange const& changed) {
        list_project_scenes();
        reconcile_views(changed);
        invalidate_scene_views(changed);
        set_asset_catalog();
        sync_active_document();
    }

    void refresh_browser() {
        finish_open_gestures();
        scene::SessionChange changed;
        try {
            if (native_project())
                changed = project_.refresh();
        } catch (...) {
            // Conflicting drafts keep their catalog but still lose deleted paths.
            refresh_content_paths();
            throw;
        }
        if (!changed.documents.empty())
            retire_imports();
        sync_project_content(changed);
        context_workspace().set_status(changed.documents.empty() ? L"Content refreshed."
                                                                 : L"Project refreshed from disk. Undo history was reset.");
    }

    void remap_content_paths(std::filesystem::path const& source, std::filesystem::path const& destination) {
        main_window().workspace.remap_content_paths(source, destination);
        for (auto const& tool : windows_.secondary()) {
            if (!tool->closing) {
                tool->workspace.remap_content_paths(source, destination);
            }
        }
    }

    void edit_content_file(AssetEvent const& event) {
        require_no_pending_saves();
        using scene::ContentFileAction;
        using enum scene::ContentFileOutcome;
        if (event.action == AssetAction::BrowseRefresh) {
            refresh_browser();
            return;
        }
        auto const action = [&] {
            switch (event.action) {
                case AssetAction::BrowseOpen:
                    return ContentFileAction::Open;
                case AssetAction::BrowseCreateFolder:
                    return ContentFileAction::CreateFolder;
                case AssetAction::BrowseRename:
                    return ContentFileAction::Rename;
                case AssetAction::BrowseMove:
                    return ContentFileAction::Move;
                case AssetAction::BrowseDuplicate:
                    return ContentFileAction::Duplicate;
                case AssetAction::BrowseDelete:
                    return ContentFileAction::Delete;
                default:
                    throw std::logic_error("Unexpected content file command.");
            }
        }();
        auto const result = scene::edit_content_file(project_.session(), {action, event.path, event.destination, event.value});
        switch (result.outcome) {
            case Open:
                context_window().open_document(result.path);
                break;
            case Changed:
                refresh_content_paths();
                break;
            case Relocated:
                remap_content_paths(result.path, result.destination);
                list_project_scenes();
                set_asset_catalog();
                sync_view();
                context_workspace().set_status(L"Moved project item.");
                break;
            case Unchanged:
                break;
        }
    }

    void navigate_project_reference(scene::ProjectReference const& reference) {
        if (reference.kind == scene::ProjectReferenceKind::Asset) {
            if (!project_.session().database()->find(reference.owner)) {
                throw std::invalid_argument("The referenced asset is no longer in the project.");
            }
            open_asset_document(reference.owner);
            return;
        }
        DocumentKey const key{DocumentKind::Scene, reference.owner};
        auto const        id = open_document(key);
        HostScope const   scope(context_host_, views_.find(id)->host);
        if (!level_document().contains(reference.entity)) {
            throw std::invalid_argument("The Scene entity is no longer available.");
        }
        context_workspace().show_reference_entity();
        select({reference.entity});
    }

    void reimport_native_asset(AssetEvent const& event) {
        auto const* record = project_.session().database()->find(event.asset);
        if (!record || record->source.empty()) {
            throw std::runtime_error("This asset has no external source.");
        }
        std::error_code error;
        bool const      relink = event.action == AssetAction::Relink || !std::filesystem::is_regular_file(record->source, error);
        auto            source = relink ? std::filesystem::path(event.value.value_or(L"")) : record->source;
        choose_native_import(ImportRequest{.source = std::move(source), .existing = record->id, .kind = record->kind(), .relink = relink});
    }

    void apply_native_asset_edit(AssetEvent const& event) {
        using enum AssetAction;
        auto const operation = [&] {
            switch (event.action) {
                case Create:
                    return scene::AssetOperation::Create;
                case Duplicate:
                    return scene::AssetOperation::Duplicate;
                case Rename:
                    return scene::AssetOperation::Rename;
                case Move:
                    return scene::AssetOperation::Move;
                case Delete:
                    return scene::AssetOperation::Delete;
                case SetMaterialParent:
                    return scene::AssetOperation::SetMaterialParent;
                case SetMaterialParameter:
                    return scene::AssetOperation::SetMaterialParameter;
                case SetMaterialTexture:
                    return scene::AssetOperation::SetMaterialTexture;
                case SetMeshSlotMaterial:
                    return scene::AssetOperation::SetMeshSlotMaterial;
                case SetTextureColorSpace:
                    return scene::AssetOperation::SetTextureColorSpace;
                case SetTextureCompression:
                    return scene::AssetOperation::SetTextureCompression;
                case SetTextureLimit:
                    return scene::AssetOperation::SetTextureLimit;
                case SetTextureMipmaps:
                    return scene::AssetOperation::SetTextureMipmaps;
                case SetMeshCollision:
                    return scene::AssetOperation::SetMeshCollision;
                case SetMeshBuildSetting:
                    return scene::AssetOperation::SetMeshBuildSetting;
                case SetTerrainParameter:
                    return scene::AssetOperation::SetTerrainParameter;
                case SculptTerrain:
                    return scene::AssetOperation::SculptTerrain;
                case ImportTerrainHeightmap:
                    return scene::AssetOperation::ImportTerrainHeightmap;
                case ImportTerrainPaintWeights:
                    return scene::AssetOperation::ImportTerrainPaintWeights;
                case BakeTerrainMesh:
                    return scene::AssetOperation::BakeTerrainMesh;
                case SetTerrainPaintMaterial:
                    return scene::AssetOperation::SetTerrainPaintMaterial;
                case SetSkyParameter:
                    return scene::AssetOperation::SetSkyParameter;
                case UpdateSceneFromSelection:
                    return scene::AssetOperation::UpdateSceneFromSelection;
                default:
                    throw std::logic_error("Unexpected asset authoring operation.");
            }
        }();
        auto database = *project_.session().database();
        auto value = event.value ? std::optional(utf8(*event.value)) : std::nullopt;
        if (event.action == Move && !event.destination.empty() && native_project()) {
            value = utf8(native_project()->asset_store().asset_folder(event.destination).generic_wstring());
        }
        scene::AssetEdit edit{.operation = operation,
                              .asset = event.asset,
                              .reference = event.reference,
                              .kind = event.kind,
                              .property = event.property,
                              .value = std::move(value),
                              .collision = event.collision,
                              .entity = event.entity,
                              .texture = event.texture_binding,
                              .terrain_brush = event.terrain_brush,
                              .terrain_stroke = event.terrain_stroke,
                              .terrain_stroke_source = event.terrain_stroke_source,
                              .terrain_stroke_breaks = event.terrain_stroke_breaks};
        if (auto const* record = database.find(event.asset);
            record && NormalComparisonJob::begin(normal_comparison_, project_.generation(), views_.active(context_host_), *record, edit)) {
            context_workspace().set_status(L"Comparing normal compression…");
            return;
        }
        std::optional<scene::EntityWorld> document;
        if (scene::asset_edit_requires_graph(edit)) {
            auto const* view = views_.find(views_.active(context_host_));
            auto const* graph = view ? authored_graph(*view) : nullptr;
            if (!graph) {
                throw std::invalid_argument("Activate a Scene for this command.");
            }
            if (event.entity && graph_entity_index(*graph, event.entity) == no_selection) {
                throw std::invalid_argument(
                    "Edit the source or make the instance independent before saving an inherited child as a Scene.");
            }
            document = *graph;
        }
        if (event.entity &&
            (operation == scene::AssetOperation::SculptTerrain || operation == scene::AssetOperation::ImportTerrainHeightmap ||
             operation == scene::AssetOperation::ImportTerrainPaintWeights || operation == scene::AssetOperation::SetTerrainPaintMaterial ||
             operation == scene::AssetOperation::SetTerrainParameter || operation == scene::AssetOperation::BakeTerrainMesh)) {
            auto const* view = views_.find(views_.active(context_host_));
            if (!view || !view->scene_state) {
                throw std::invalid_argument("Open the Scene containing this terrain.");
            }
            assets::AssetId                      created;
            std::optional<assets::AssetDatabase> asset_only;
            static_cast<void>(edit_graph(*view, [&](auto& draft, GraphEdit& catalog) -> std::optional<scene::EntityId> {
                auto const* authored = authored_graph(*view);
                if (!draft.contains(event.entity) ||
                    (!view->scene_state->source_edit && (!authored || !scene::geometry_component(*authored, event.entity)))) {
                    throw std::invalid_argument("Open the source Scene to edit inherited terrain data.");
                }
                catalog.label = "Edit terrain regions";
                auto result = scene::edit_terrain_regions(draft, catalog.write(), edit);
                if (operation == scene::AssetOperation::BakeTerrainMesh) {
                    created = result.selected;
                }
                if (result.changed && !result.level_changed) {
                    // A shared stroke or mesh bake has no placement edit to publish.
                    asset_only = std::move(catalog.staged);
                    return std::nullopt;
                }
                return result.changed ? std::optional{event.entity} : std::nullopt;
            }));
            if (asset_only) {
                change_native_assets(std::move(*asset_only), created);
            } else if (created) {
                set_asset_catalog(created);
            }
            return;
        }
        SceneDocument const* grid = nullptr;
        assets::AssetId      grid_owner;

        if (operation == scene::AssetOperation::SculptTerrain || operation == scene::AssetOperation::ImportTerrainHeightmap ||
            operation == scene::AssetOperation::ImportTerrainPaintWeights || operation == scene::AssetOperation::SetTerrainPaintMaterial ||
            operation == scene::AssetOperation::SetTerrainParameter || operation == scene::AssetOperation::SetMeshSlotMaterial) {
            auto const locate = [&](SceneDocument const& document, assets::AssetId owner) {
                for (auto const id : document.entities()) {
                    if (auto const* placement = scene::geometry_component(document, id);
                        placement && placement->terrain_region && placement->mesh == edit.asset && (!event.entity || event.entity == id)) {
                        grid = &document;
                        grid_owner = owner;

                        edit.entity = id;
                        break;
                    }
                }
            };
            for (auto const& record : database.records()) {
                if (!grid && record.kind() == assets::AssetKind::Scene && std::ranges::contains(record.dependencies(), event.asset)) {
                    locate(record.get<assets::SceneAsset>()->graph, record.id);
                }
            }
        }
        std::optional<SceneDocument> grid_draft;
        auto const                   result = [&] {
            if (grid) {
                grid_draft = *grid;
                return scene::edit_terrain_regions(*grid_draft, database, edit);
            }
            return document ? scene::apply_asset_edit(*document, database, edit) : scene::apply_asset_edit(database, edit);
        }();
        if (!result.changed) {
            return;
        }
        if (result.level_changed) {
            if (!grid_draft) {
                throw std::logic_error("Graph mutations must use the graph authoring command path.");
            }
            auto const changed =
                project_.session().commit({.scene = grid_owner,
                                           .document = std::move(grid_draft),
                                           .database = std::make_shared<assets::AssetDatabase const>(std::move(database))});
            publish_asset_changes(changed, result.selected);
            return;
        }
        if ((operation == scene::AssetOperation::Create || operation == scene::AssetOperation::Duplicate) && native_project() &&
            !event.destination.empty()) {
            auto const& store = native_project()->asset_store();
            database.move(result.selected, store.asset_folder(event.destination));
        }
        change_native_assets(std::move(database), result.selected);
    }

    std::wstring project_name() const {
        auto const* project = native_project();
        return project ? wide(project->descriptor().name) : L"";
    }

    void sync_host(Workspace& workspace, HostId host, bool const detached) {
        HostScope const scope(context_host_, host);
        workspace.set_live_world(scene_runtime().viewport.play(), scene_runtime().viewport.simulation());
        std::vector<DocumentTab> tabs;
        auto const               active = views_.active(host);
        for (auto const& view : views_.ordered()) {
            if (view.host == host && document_exists(view.document)) {
                auto title = document_name(view.document);
                if (view.scene_view_number > 1) {
                    title += std::format(L" · View {}", view.scene_view_number);
                }
                tabs.push_back({.view = view.id,
                                .document = view.document,
                                .title = std::move(title),
                                .dirty = project_.session().dirty(view.document),
                                .asset_state = view.asset_state,
                                .scene_state = view.scene_state,
                                .project_settings_state = view.project_settings_state,
                                .project_settings =
                                    view.project_settings_state && native_project() ? project_.session().settings_snapshot() : nullptr});
            }
        }
        auto const* view = views_.find(active);
        auto const  active_tab = std::ranges::find(tabs, active, &DocumentTab::view);
        auto const  target = edit_target(view);
        workspace.set_source_edit_name(target && view->scene_state && view->scene_state->source_edit ? document_name(*target) : L"");
        workspace.set_view(active_tab != tabs.end() ? active_tab->title : L"", project_name(), target && project_.session().dirty(*target),
                           view && view->scene_state ? scene_view().transform_tool : TransformTool::Select,
                           scene_runtime().viewport.frame(), preferences_, static_cast<bool>(native_project()));
        workspace.set_history({project_.generation(), target},
                              target ? project_.session().preview_restore(scene::HistoryDirection::Undo, target, history_hint_documents)
                                     : scene::HistoryPreview{},
                              target ? project_.session().preview_restore(scene::HistoryDirection::Redo, target, history_hint_documents)
                                     : scene::HistoryPreview{});
        workspace.set_document_tabs(std::move(tabs), active, detached);
        sync_navigation(workspace, true);
        workspace.set_completed_frame(scene_runtime().completed_frame);
        if (view && view->project_settings_state) {
            workspace.set_quality_preview(last_scene_availability_);
        }
        workspace.set_unsaved_actions(project_.session().unsaved_actions());
        workspace.bind_preferences(preferences_view_);
        if (!view || !view->scene_state)
            workspace.clear_scene_instance_context();
    }

    void sync_view() {
        {
            HostScope const scope(context_host_, main_document_host);
            sync_host(main_window().workspace, {}, false);
        }
        for (auto& tool : windows_.secondary()) {
            if (!tool->closing) {
                auto const      source = tool->panel && *tool->panel < DockPanel::Content ? panel_source(*tool) : tool->host;
                HostScope const scope(context_host_, source);
                sync_host(tool->workspace, source, true);
            }
        }
    }

    void sync_scene_host(HostId host) {
        HostScope const scope(context_host_, host);
        if (!active_level_id() || IsIconic(context_window().handle())) {
            return;
        }
        if (scene_runtime().viewport.publication_pending()) {
            refresh_scene_render();
            sync_host(context_workspace(), host, host != main_document_host);
        }
        sync_outliner();
        sync_inspector();
    }

    void sync_active_document() {
        TAJS_PROFILE_SCOPE_CATEGORY("Active document synchronization", diagnostics::Category::Editor);
        sync_view();
        sync_graph_panels(main_document_host);
        sync_scene_host(main_document_host);
        for (auto& tool : windows_.secondary()) {
            if (tool->role == WindowRole::Document && !tool->closing) {
                sync_scene_host(tool->host);
            }
        }
        refresh_asset_references(context_workspace().reference_target());
    }

    void reconcile_views(scene::SessionChange const& edited) {
        for (auto key : edited.documents) {
            if (key.kind == DocumentKind::Asset && (project_.session().is_scene(key.id) || views_.find({DocumentKind::Scene, key.id}))) {
                key.kind = DocumentKind::Scene;
            }
            auto const* view = views_.find(key);
            if (view && !document_exists(key)) {
                erase_document_views(key);
            }
        }
    }

    bool affects_level(scene::SessionChange const& edited, scene::SessionScene const& level) const {
        auto const id = level.id;
        if (std::ranges::contains(edited.render_inputs, DocumentKey{DocumentKind::Scene, id}) ||
            std::ranges::contains(edited.render_inputs, DocumentKey{DocumentKind::Asset, id}) ||
            std::ranges::contains(edited.render_inputs, DocumentKind::ProjectSettings, &DocumentKey::kind)) {
            return true;
        }
        auto                                                     pending = scene::graph_asset_references(*level.document);
        std::unordered_set<assets::AssetId, assets::AssetIdHash> seen;
        while (!pending.empty()) {
            auto const asset = pending.back();
            pending.pop_back();
            if (!seen.insert(asset).second) {
                continue;
            }
            if (std::ranges::contains(edited.render_inputs, DocumentKey{DocumentKind::Asset, asset}) ||
                std::ranges::contains(edited.render_inputs, DocumentKey{DocumentKind::Scene, asset})) {
                return true;
            }
            if (auto const* record = project_.session().database()->find(asset)) {
                auto const dependencies = record->dependencies();
                pending.insert(pending.end(), dependencies.begin(), dependencies.end());
            }
        }
        return false;
    }

    void invalidate_scene_views(scene::SessionChange const& edited) {
        bool const settings_only = edited.render_inputs.size() == 1 && edited.render_inputs.front().kind == DocumentKind::ProjectSettings;
        for (auto const& view : views_.ordered()) {
            if (view.document.kind == DocumentKind::Scene) {
                auto const* level = project_.session().find_scene(view.document.id);
                if (std::ranges::contains(edited.documents, view.document))
                    scene_runtimes_.at(view.id).viewport.invalidate_overlay();
                if (!edited.render_inputs.empty() && level && level->document && affects_level(edited, *level)) {
                    auto& runtime = scene_runtimes_.at(view.id);
                    if (settings_only) {
                        auto const& settings = project_.session().settings();
                        runtime.viewport.update_settings(*level->document, *view.scene_state, effective_frame(&settings),
                                                         settings.values.camera_clipping());
                        continue;
                    }
                    // A sibling Edit view can commit while this session runs its launch snapshot.
                    // Stop requests a fresh publication of the latest working Scene.
                    if (runtime.viewport.live()) {
                        continue;
                    }
                    runtime.walking.reset();
                    runtime.viewport.invalidate_publication();
                }
            }
        }
    }

    void refresh_scene_render() {
        if (!active_level_id()) {
            return;
        }
        auto& runtime = scene_runtime();
        auto& viewport = runtime.viewport;
        try {
            auto const previous_renderer = viewport.diagnostics_id();
            auto const previous_camera = scene_view().preview_camera;
            scene_view().camera_clipping = project_.session().settings().values.camera_clipping();
            bool const first_frame = !scene_view().framed;
            viewport.refresh(level_document(), *project_.session().database(), scene_view(),
                             effective_frame(&project_.session().settings()), shader_assets_, gpu_->resources);
            if (first_frame) {
                auto camera = scene_view().camera;
                if (camera_store().restore(active_level_id(), camera)) {
                    viewport.set_camera(scene_view(), camera, true);
                    scene_view().bookmark = camera;
                }
            }
            if (previous_renderer != viewport.diagnostics_id()) {
                runtime.completed_frame.reset();
            }
            if (previous_camera && !scene_view().preview_camera) {
                context_workspace().set_status(L"The preview camera is no longer available.");
            }
        } catch (std::exception const& error) {
            viewport.publication_failed();
            core::log_format(core::LogLevel::Warning, "editor", "Viewport publish failed: {}", error.what());
            context_workspace().set_status(L"Viewport update failed. " + wide(error.what()));
        }
    }

    FrameOptions effective_frame(scene::ProjectRenderSettings const* settings) const {
        auto frame = frame_options(settings ? settings->values : scene::RenderSettings{});
        frame.ambient_occlusion = frame.ambient_occlusion && !no_ao_override_;
        return frame;
    }

    bool persist_preferences() {
        return Workspace::apply_preferences_draft(*preferences_view_, [this](EditorPreferences const& draft) {
            auto next = draft;
            next.workspace = preferences_.workspace;
            next.floating_panels = preferences_.floating_panels;
            if (mode_ != EditorMode::Transient || !preferences_path_.empty()) {
                if (preferences_path_.empty()) {
                    preferences_path_ = editor_preferences_path();
                }
                save_editor_preferences(preferences_path_, next);
            }
            if (gpu_ && next.streaming_allocation_limit_mib != preferences_.streaming_allocation_limit_mib)
                gpu_->device.set_streaming_allocation_limit(next.streaming_allocation_limit_bytes());
            if (gpu_) {
                auto const policy = next.residency_policy();
                if (policy != preferences_.residency_policy()) {
                    gpu_->device.set_residency_policy(policy);
                }
            }
            preferences_ = std::move(next);
        });
    }

    bool apply_pending_preferences() {
        bool const applied = persist_preferences();
        sync_view();
        sync_inspector();
        main_window().workspace.set_status(applied ? L"" : L"Could not apply preferences. Open Settings for details.");
        return applied;
    }

    void save_preferences() {
        if (mode_ == EditorMode::Transient && preferences_path_.empty()) {
            return;
        }
        try {
            if (preferences_path_.empty()) {
                preferences_path_ = editor_preferences_path();
            }
            save_editor_preferences(preferences_path_, preferences_);
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not save editor preferences: {}", error.what());
            main_window().workspace.set_status(L"Applied for this session. " + wide(error.what()));
        }
    }

    void sync_document() {
        if (active_level_id()) {
            sync_outliner();
            sync_inspector();
        }
        sync_view();
        refresh_asset_references(context_workspace().reference_target());
    }

    Bounds navigation_selection_volume(float padding) const {
        auto const& selected = scene_runtime().viewport.selection_bounds();
        if (!selected) {
            throw std::invalid_argument("Select an object with visible bounds first.");
        }
        Bounds     volume{};
        auto const extent = XMVectorReplicate(padding);
        XMStoreFloat3(&volume.min, XMLoadFloat3(&selected->min) - extent);
        XMStoreFloat3(&volume.max, XMLoadFloat3(&selected->max) + extent);
        return volume;
    }

    void begin_navigation_job(DocumentView const& view, bool bake) {
        auto const& projection = graph_projection(view);
        NavigationJob::submit(navigation_job_, {view.id, project_.generation(), projection.level, projection.catalog}, bake,
                              scene_runtime().navigation.preview_mesh);
        sync_navigation(context_workspace(), true);
    }

    void finish_normal_comparison() {
        if (!normal_comparison_)
            return;
        auto const* view = views_.find(normal_comparison_->view);
        bool const live = view && view->document.id == normal_comparison_->asset && project_.generation() == normal_comparison_->generation;
        auto const current = live ? project_.session().database() : nullptr;
        if (!normal_comparison_->ready(project_.generation(), current.get()) || actions_.transition() || import_pending())
            return;
        // Publishing a catalog edit would finish an unrelated transform.
        if (live &&
            std::ranges::any_of(scene_runtimes_, [](auto const& entry) { return entry.second.gesture || entry.second.terrain_gesture; }))
            return;
        auto job = std::move(normal_comparison_);
        if (!live)
            return;
        HostScope const scope(context_host_, view->host);
        try {
            auto result = job->take(project_.generation(), current.get());
            if (!result) {
                context_workspace().set_status(L"Texture changed. Discarded the earlier normal comparison.");
                return;
            }
            auto database = *current;
            database.replace(job->asset, std::move(*result));
            change_native_assets(std::move(database), {}, {}, {}, "Compare normal compression");
            context_workspace().set_status(L"Normal comparison ready. Save the texture to keep it.");
        } catch (std::exception const& error) {
            context_workspace().set_status(L"Normal comparison failed. " + wide(error.what()));
        }
    }

    void finish_navigation_job() {
        if (!navigation_job_) {
            return;
        }
        auto const*            view = views_.find(navigation_job_->inputs.view);
        bool const             live = view && navigation_job_->inputs.generation == project_.generation();
        auto const*            current = live ? project_.session().find_scene(view->document.id) : nullptr;
        NavigationInputs const inputs{live ? view->id : 0U, project_.generation(), current ? current->document : nullptr,
                                      current ? project_.session().database() : nullptr};
        if (!navigation_job_->ready(inputs)) {
            return;
        }
        auto job = std::move(navigation_job_);
        if (!live) {
            return;
        }
        HostScope const scope(context_host_, view->host);
        try {
            auto result = job->take(inputs);
            if (!result) {
                context_workspace().set_status(inputs == job->inputs ? L"Navigation build canceled."
                                                                     : L"Scene inputs changed. Rebuild navigation.");
            } else if (result->document) {
                auto const edited = project_.session().commit({.scene = view->document.id, .document = std::move(*result->document)});
                scene_runtimes_.at(inputs.view).navigation.document.reset();
                invalidate_scene_views(edited);
                sync_active_document();
                context_workspace().set_status(L"Navigation baked. Save the Scene to keep it.");
            } else {
                auto& runtime = scene_runtimes_.at(inputs.view);
                auto& nav = runtime.navigation;
                nav.document = inputs.document;
                nav.catalog = inputs.catalog;
                nav.samples = std::move(result->samples);
                nav.edges = std::move(result->edges);
                nav.preview_mesh = std::move(result->preview_mesh);
                nav.status = std::format(L"Preview · {} samples", result->sample_count);
                if (result->tile_failed)
                    nav.status += L" · Recast unavailable";
                else if (!nav.edges.empty())
                    nav.status += L" · Recast";
                nav.preview = true;
                runtime.viewport.invalidate_overlay();
            }
        } catch (std::exception const& error) {
            context_workspace().set_status(L"Navigation build failed. " + wide(error.what()));
        }
        sync_navigation(context_workspace(), true);
    }

    void sync_navigation(Workspace& workspace, bool publish = false) {
        if (!active_level_id() || !scene_view().navigation_tools || scene_view().source_edit) {
            return;
        }
        auto&       runtime = scene_runtime();
        auto&       nav = runtime.navigation;
        auto const& projection = graph_projection(*views_.find(views_.active(context_host_)));
        if (nav.document != projection.level || nav.catalog != projection.catalog) {
            NavigationOverlay updated{.document = projection.level, .catalog = projection.catalog};
            updated.preview_mesh = std::move(nav.preview_mesh);
            auto const& settings = updated.document->navigation;
            if (!settings) {
                updated.status = L"Set bake bounds";
            } else if (!settings->bake) {
                updated.status = L"Ready to preview or bake";
            } else {
                updated.status = L"Bake out of date";
                try {
                    if (auto const surface = scene::current_navigation(*updated.document, *updated.catalog)) {
                        updated.status = std::format(L"Baked · {} samples", surface->sample_count());
                        updated.samples = surface->sample_positions(4800U);
                    }
                } catch (std::exception const& error) {
                    updated.status = L"Check navigation settings";
                    core::log_format(core::LogLevel::Warning, "editor", "Could not check the navigation bake: {}", error.what());
                }
            }
            nav = std::move(updated);
            runtime.viewport.invalidate_overlay();
            publish = true;
        }
        if (publish) {
            auto const&  settings = nav.document->navigation;
            bool const   busy = navigation_job_ && navigation_job_->inputs.view == views_.active(context_host_);
            std::wstring status = nav.status;
            if (busy) {
                status = navigation_job_->canceled() ? L"Canceling…" : navigation_job_->bake ? L"Baking navigation…" : L"Building preview…";
            }
            workspace.set_navigation(settings ? &*settings : nullptr, std::move(status), nav.preview, busy);
        }
    }

    void sync_outliner() {
        if (scene_runtime().viewport.live()) {
            return;
        }
        auto& workspace = context_workspace();
        if (auto const* view = views_.find(views_.active(context_host_)); view && view->scene_state) {
            auto const& projection = graph_projection(*view);
            workspace.set_scene_instance_context(*projection.source, projection.resolved,
                                                 projection.source_edit ? projection.source_edit->placement : 0);
        }
        if (scene_runtime().viewport.failed() || !scene_runtime().viewport.available()) {
            workspace.set_scene(level_document(), hidden_graph_entities(level_document(), scene_view().hidden));
        } else {
            workspace.set_scene(level_document(), scene_runtime().viewport.hidden());
        }
        sync_graph_panels(context_host_);
    }

    void change_viewport_visibility(std::unordered_set<scene::EntityId> hidden) {
        auto& viewport = scene_runtime().viewport;
        if (!active_level_id() || !viewport.available() || viewport.failed()) {
            return;
        }
        viewport.set_visibility(level_document(), *project_.session().database(), scene_view(), std::move(hidden));
        sync_outliner();
        sync_outline(selection_index());
    }

    int selection_index(Selection selection) const { return graph_entity_index(level_document(), selection.id); }

    int selection_index() const { return selection_index({scene_view().document->primary()}); }

    void sync_inspector() {
        if (scene_runtime().viewport.live()) {
            return;
        }
        int const index = selection_index();
        sync_outline(index);
        context_workspace().set_inspector(level_document(), index);
        sync_graph_panels(context_host_);
    }

    void sync_outline(int const index) {
        auto& viewport = scene_runtime().viewport;
        if (viewport.live()) {
            return;
        }
        scene_runtime().selection_world.reset();
        SelectionOutline outline;
        if (active_level_id() && index >= 0 && viewport.available() && !viewport.failed() && !viewport.is_hidden(index)) {
            scene::EntityTransforms const transforms(level_document());
            auto const                    world = transforms.world(index);
            outline = SelectionOutline(level_document(), transforms, static_cast<std::size_t>(index));
            XMStoreFloat4x4(&scene_runtime().selection_world.emplace(), world);
            if (auto const terrain =
                    scene::terrain_data(level_document(), *project_.session().database(), scene_view().document->primary())) {
                if (terrain->terrain && !terrain->terrain->cutout_cells.empty() &&
                    std::ranges::none_of(viewport.world().sections,
                                         [&](auto const& section) { return section.id == scene_view().document->primary(); })) {
                    // A fully cut terrain is still selectable and frameable in the Outliner.
                    auto bounds = scene::mesh_bounds(*terrain->primitives.front().mesh, world);
                    for (auto const& primitive : terrain->primitives) {
                        auto const chunk = scene::mesh_bounds(*primitive.mesh, world);
                        XMStoreFloat3(&bounds.min, XMVectorMin(XMLoadFloat3(&bounds.min), XMLoadFloat3(&chunk.min)));
                        XMStoreFloat3(&bounds.max, XMVectorMax(XMLoadFloat3(&bounds.max), XMLoadFloat3(&chunk.max)));
                    }
                    outline = SelectionOutline(bounds);
                }
            }
        }
        viewport.set_outline(std::move(outline));
    }

    std::optional<TransformGizmo> viewport_gizmo(XMFLOAT2 viewport) const {
        if (scene_runtime().viewport.simulating() || scene_view().terrain_sculpt || scene_view().transform_tool == TransformTool::Select ||
            !scene_runtime().selection_world || scene_runtime().viewport.frame().output == Output::ShadowMap) {
            return std::nullopt;
        }
        auto const* start = scene_runtime().gesture.initial_world();
        auto const& world = start && scene_view().transform_tool != TransformTool::Move ? *start : *scene_runtime().selection_world;
        return make_transform_gizmo(scene_view().camera, XMLoadFloat4x4(&world), viewport, scene_view().transform_tool, local_transform_);
    }

    void frame_selection() {
        if (!active_level_id()) {
            if (auto const found = document_previews_.find(views_.active(context_host_)); found != document_previews_.end()) {
                found->second->frame();
            }
            return;
        }
        auto const& selected = scene_runtime().viewport.selection_bounds();
        if (scene_view().preview_camera || !selected) {
            return;
        }
        auto const size = context_window().viewport_size();
        if (size.cx <= 0 || size.cy <= 0) {
            return;
        }
        auto const  min = XMLoadFloat3(&selected->min);
        auto const  max = XMLoadFloat3(&selected->max);
        auto const  center = (max + min) * 0.5F;
        float const radius = std::max(0.15F, XMVectorGetX(XMVector3Length(max - min)) * 0.5F);
        auto const  projection = scene_view().camera.projection(static_cast<float>(size.cx) / static_cast<float>(size.cy));
        float const scale = std::max(std::abs(XMVectorGetX(projection.r[0])), std::abs(XMVectorGetY(projection.r[1])));
        float const distance = radius * std::sqrt(1.0F + scale * scale) * 1.1F + scene_view().camera.near_distance_m;
        XMStoreFloat3(&scene_view().camera.position, center - scene_view().camera.forward() * distance);
        scene_runtime().viewport.set_camera(scene_view(), scene_view().camera, false);
        context_window().focus_scene();
    }

    void select(Selection selection) {
        scene_view().document->select(selection.id);
        sync_graph_selection(*scene_view().document);
        context_workspace().reveal_selection();
    }

    void change(SceneDocument const& document, Selection selection, std::string label = {}) {
        if (!active_level_id()) {
            throw std::invalid_argument("Activate a Scene for this command.");
        }
        auto const* view = views_.find(views_.active(context_host_));
        if (auto const target = source_edit_target(view)) {
            if (auto source = source_context_draft(*view, document)) {
                publish_source_edit(target->id, std::move(*source), *project_.session().database());
            }
            return;
        }
        auto const edited =
            project_.session().commit({.scene = active_level_id(), .document = authored_level_edit(document), .label = std::move(label)});
        if (scene_view().document->primary() != selection.id) {
            scene_view().document->select(selection.id);
        }
        context_workspace().set_status({});
        sync_edited_catalog(edited);
        invalidate_scene_views(edited);
        if (scene_runtime().viewport.failed()) {
            scene_runtime().viewport.invalidate_publication();
        }
        sync_active_document();
    }

    struct HistoryRequest {
        scene::HistoryDirection    direction;
        std::optional<DocumentKey> target;
    };

    std::optional<HistoryRequest> history_request(Action action) const {
        bool const project_wide = action == Action::UndoProject || action == Action::RedoProject;
        auto const target = project_wide ? std::nullopt : edit_target(views_.find(views_.active(context_host_)));
        if (!project_wide && !target) {
            return {};
        }
        auto const direction =
            action == Action::Undo || action == Action::UndoProject ? scene::HistoryDirection::Undo : scene::HistoryDirection::Redo;
        return HistoryRequest{direction, target};
    }

    void restore(Event const& event) {
        finish_open_gestures();
        auto const request = history_request(event.action);
        if (!request) {
            return;
        }
        auto const& [direction, target] = *request;
        auto const proposal = project_.session().preview_restore(direction, target, 0);
        if (event.history_action &&
            (proposal.action != event.history_action || event.history_scope != HistoryScope{project_.generation(), target})) {
            context_workspace().set_status(L"History changed. Review the action again.");
            return;
        }
        if (proposal.writes_project && saves_pending()) {
            context_workspace().set_status(L"Finish the queued saves before changing project paths.");
            return;
        }
        if (!proposal.conflict.empty()) {
            context_workspace().set_status(wide(proposal.conflict));
            return;
        }
        auto const edited = project_.session().restore(direction, target);
        if (edited.documents.empty() && !edited.catalog_changed) {
            return;
        }
        if (edited.relocation) {
            remap_content_paths(edited.relocation->source, edited.relocation->destination);
        }
        sync_edited_catalog(edited);
        reconcile_views(edited);
        context_workspace().set_status({});
        invalidate_scene_views(edited);
        sync_active_document();
        context_workspace().reveal_selection();
    }

    void dispatch_intent(ProjectSettingsCommand const& command, HostId host) {
        auto const* view = views_.find(command.view);
        if (actions_.transition() || !view || view->host != host || view->document != command.document ||
            project_.session().settings_document() != command.document) {
            return;
        }
        auto       settings = project_.session().settings();
        auto const value = command.value ? std::optional(utf8(*command.value)) : std::nullopt;
        auto const text = value ? std::optional<std::string_view>(*value) : std::nullopt;
        if (command.diagnostics) {
            scene::edit_diagnostics_setting(settings.diagnostics, command.property, text);
        } else {
            scene::edit_render_setting(settings.values, command.property, text);
        }
        auto const edited = project_.session().commit({.settings = std::move(settings)});
        context_workspace().set_status({});
        invalidate_scene_views(edited);
        sync_active_document();
    }

    void set_viewport_camera(Camera next, bool camera_cut = true) {
        if (active_level_id() && !scene_view().preview_camera && scene_runtime().viewport.available() &&
            !scene_runtime().viewport.failed()) {
            scene_runtime().viewport.set_camera(scene_view(), next, camera_cut);
            context_window().focus_scene();
        }
    }

    void set_camera_preview(scene::EntityId entity) {
        if (scene_runtime().viewport.live()) {
            throw std::invalid_argument("Stop playback before previewing a Camera.");
        }
        if (!active_level_id() || entity == scene_view().preview_camera) {
            return;
        }
        finish_open_gestures();
        if (entity && !level_document().has<scene::CameraComponent>(entity)) {
            throw std::invalid_argument("Select an entity with a Camera component.");
        }
        auto& runtime = scene_runtime();
        runtime.walking.reset();
        scene_view().preview_camera = entity;
        runtime.viewport.invalidate_publication();
        context_workspace().set_status(entity ? L"Camera preview." : L"Editor camera.");
    }

    void align_camera_to_viewport(scene::EntityId const id) {
        if (!level_document().try_get<scene::CameraComponent>(id)) {
            throw std::invalid_argument("Select an entity with a Camera component.");
        }
        auto document = level_document();
        scene::set_world_view(document, id, scene_view().camera);
        change(document, {id}, "Align Camera to viewport");
        context_workspace().set_status(L"Aligned Camera to viewport.");
    }

    void change_environment(scene::Environment const& environment) {
        auto document = level_document();
        if (auto const* current = scene::authored_environment(document);
            (current != nullptr ? *current : scene::Environment{}) == environment) {
            return;
        }
        scene::set_scene_environment(document, *project_.session().database(), environment);
        change(document, {scene_view().document->primary()});
    }

    void new_level(std::filesystem::path const& folder = {}) {
        auto const id = project_.create_scene(folder);
        list_project_scenes();
        set_asset_catalog();
        open_document({DocumentKind::Scene, id});
    }

    std::filesystem::path experiment_directory() const {
        return scripted_experiments_.empty() ? editor_preferences_path().parent_path() / "experiments" : scripted_experiments_;
    }

    bool comparison_available() const { return !last_experiment_.empty() && comparison_generation_ == project_.generation(); }

    void start_experiment(capture::Experiment draft, scene::AssetCatalog catalog) {
        if (experiment_.valid()) {
            context_workspace().set_status(L"A comparison is already running.");
            return;
        }
        auto const folder = experiment_directory() / std::format("{:%Y%m%d-%H%M%S}-{}",
                                                                 std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()),
                                                                 assets::asset_id_string(assets::new_asset_id()));
        experiment_host_ = context_host_;
        experiment_generation_ = project_.generation();
        // The editor retains the working catalog until its inputs are on disk.
        // Run the same headless command on a separate device so neither variant
        // can consume the viewport's histories, settings or resource budgets.
        experiment_ =
            core::async(core::Priority::Background, [draft = std::move(draft), catalog = std::move(catalog), folder,
                                                     executable = application::executable_path(), validation = validation_]() mutable {
                capture::preserve_experiment(draft, *catalog, folder);
                catalog.reset();
                auto const                result = folder / "first";
                std::vector<std::wstring> arguments{L"--replay-experiment", folder.wstring(), L"--capture-dir", result.wstring()};
                if (validation) {
                    arguments.emplace_back(L"--validate");
                }
                auto const process = platform::run_process(executable, arguments, executable.parent_path(), std::chrono::minutes(10));
                if (process.timed_out || process.exit_code) {
                    capture::discard_interrupted_first_run(folder, process.completed_process_id);
                }
                if (process.timed_out) {
                    throw std::runtime_error("Comparison timed out. The frozen inputs are available in the experiments folder.");
                }
                if (process.exit_code || !std::filesystem::is_regular_file(result / "index.html")) {
                    throw std::runtime_error("Headless capture failed. " + process.output);
                }
                return result / "index.html";
            });
        context_workspace().set_status(L"Capturing both renderers…");
    }

    void tick_experiment() {
        if (!experiment_.valid() || experiment_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        bool const current = experiment_generation_ == project_.generation();
        try {
            auto path = experiment_.get();
            if (current) {
                last_experiment_ = std::move(path);
                comparison_generation_ = experiment_generation_;
                host_workspace(experiment_host_).set_status(L"Comparison ready. Open it from Capture.");
            }
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "editor", "Comparison failed: {}", error.what());
            if (current) {
                host_workspace(experiment_host_).set_status(L"Comparison failed. " + wide(error.what()));
            }
        }
    }

    void compare_renderers() {
        if (!active_level_id() || scene_runtime().viewport.live() || experiment_.valid()) {
            context_workspace().set_status(L"Start one comparison at a time from an Edit viewport.");
            return;
        }
        // A preview clock can advance while a previous pose is queued. Extract
        // the displayed camera and all clocks from the same Editor World now.
        refresh_scene_render();
        auto const& viewport = scene_runtime().viewport;
        auto const  size = context_window().viewport_size();
        if (!viewport.available() || viewport.failed() || size.cx <= 0 || size.cy <= 0) {
            context_workspace().set_status(L"Comparison needs a visible Scene viewport.");
            return;
        }
        auto const&         view = scene_view();
        auto const&         preview = *view.editor_world();
        auto const&         frame = viewport.frame();
        capture::Experiment draft;
        draft.scene = active_level_id();
        if (native_project()) {
            draft.project = native_project()->descriptor().id;
        }
        draft.working_state = true;
        draft.settings = project_.session().settings().values;
        draft.settings.ao_enabled = frame.ambient_occlusion;
        draft.camera = viewport.display_camera(view);
        draft.camera_entity = viewport.world().camera_entity;
        draft.hidden.assign(view.hidden.begin(), view.hidden.end());
        std::ranges::sort(draft.hidden);
        draft.clips = preview.playback();
        if (preview.clock()) {
            draft.sky = *preview.clock();
        }
        draft.particle_time = preview.particle_time();
        draft.width = static_cast<unsigned>(size.cx);
        draft.height = static_cast<unsigned>(size.cy);
        using enum scene::PrimaryVisibility;
        draft.variants[0] = {frame.primary_visibility, frame.technique};
        draft.variants[1] = {frame.primary_visibility == Raster ? SoftwareRay : Raster, frame.technique};
        draft.diagnostics = {Output::BaseColor, Output::Normals};
        draft.light_slot = frame.debug_light;

        auto        catalog = project_.session().database();
        auto const& projection = graph_projection(*views_.find(views_.active(context_host_)));
        if (projection.source_edit) {
            auto mounted = *projection.level;
            static_cast<scene::EntityWorld&>(mounted) = mounted_source(*projection.source, projection.source_edit->placement);
            mounted.active_camera = projection.document.active_camera;
            mounted.active_environment = projection.document.active_environment;
            auto record = *catalog->find(draft.scene);
            record.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{std::move(mounted)});
            record.deferred_payload.reset();
            catalog = std::make_shared<assets::AssetDatabase const>(catalog->with_changes({&record, 1}));
        }
        context_workspace().show_experiment(std::move(draft), [this, catalog = std::move(catalog), host = context_host_,
                                                               generation = project_.generation()](capture::Experiment chosen) {
            enqueue_dialog_action(
                [&] {
                    return [this, catalog, generation, chosen = std::move(chosen)]() mutable {
                        if (generation == project_.generation()) {
                            start_experiment(std::move(chosen), catalog);
                        }
                    };
                },
                false, host);
        });
    }

    void capture(bool converged) {
        if (!active_level_id()) {
            return;
        }
        auto& viewport = scene_runtime().viewport;
        if (viewport.publication_pending()) {
            refresh_scene_render();
        }
        if (!viewport.available() || viewport.failed()) {
            return;
        }
        if (converged && viewport_capture_) {
            context_workspace().set_status(L"A converged PNG export is already running.");
            return;
        }
        auto const        frame = viewport.frame();
        auto const        camera = viewport.display_camera(scene_view());
        auto const        index = static_cast<unsigned>(frame.output);
        auto const* const shadow_name = techniques[static_cast<unsigned>(frame.technique)].file_stem;
        auto              path = context_window().select_capture(level_name() + L"-" + shadow_name + L"-" + outputs[index].file_stem +
                                                                 (converged ? L"-converged.png" : L".png"));
        SIZE const        size = context_window().viewport_size();
        if (path.empty() || size.cx <= 0 || size.cy <= 0) {
            return;
        }
        if (!converged) {
            // The explicit snapshot command is synchronous. Keep all recording
            // on the device owner, including a capture of a just-edited view.
            recording_.drain();
            recording_.poll();
            auto snapshot = viewport.request(size, {.render = true, .pipelines = {}}, camera, {}, {});
            viewport.invalidate_overlay();
            std::vector<std::uint8_t> pixels;
            recording_.submit([this, &pixels, size, focus = foreground_viewport(), snapshot = std::move(snapshot)]() mutable {
                apply_viewport_focus(std::move(focus));
                pixels = snapshot.capture(size);
            });
            recording_.drain();
            recording_.poll();
            platform::write_png(path, static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy), pixels);
            context_workspace().set_status(L"Saved " + path.filename().wstring());
            return;
        }

        viewport_capture_ = std::make_shared<ViewportCapture>(ViewportCapture{.path = std::move(path),
                                                                              .renderer = {},
                                                                              .refinement = CaptureRefinement(frame),
                                                                              .camera = camera,
                                                                              .extent = size,
                                                                              .host = context_host_,
                                                                              .last_progress = Clock::now(),
                                                                              .world = viewport.world()});
        update_capture_status(context_host_, L"Rendering converged PNG…");
    }

    void update_capture_status(HostId origin, std::wstring status) {
        bool const pending = static_cast<bool>(viewport_capture_);
        main_window().workspace.set_capture_pending(pending);
        main_window().workspace.set_status(status);
        for (auto const& window : windows_.secondary()) {
            if (!window->closing) {
                window->workspace.set_capture_pending(pending);
                if (window->host == origin) {
                    window->workspace.set_status(status);
                }
            }
        }
    }

    void finish_capture(HostId origin, std::wstring status) {
        viewport_capture_.reset();
        update_capture_status(origin, std::move(status));
    }

    void tick_capture(Clock::time_point now) {
        if (!viewport_capture_)
            return;
        auto&      job = *viewport_capture_;
        auto const origin = job.host;
        try {
            if (job.error)
                std::rethrow_exception(job.error);
            if (job.readback && gpu_->device.submission_complete(job.submission)) {
                platform::write_png(job.path, static_cast<unsigned>(job.extent.cx), static_cast<unsigned>(job.extent.cy),
                                    job.readback->pixels());
                auto status = L"Saved " + job.path.filename().wstring();
                if (auto const samples = job.renderer->path_samples()) {
                    status += std::format(L" ({} samples/pixel)", samples);
                }
                finish_capture(origin, std::move(status));

                return;
            }
            // Cancel drops the UI reference. Only this identity can publish a file.
            batch_.emplace_back([this, capture = viewport_capture_, now] {
                try {
                    record_capture(*capture, now);
                } catch (graphics::DeviceRemovedError const&) {
                    throw;
                } catch (...) {
                    capture->error = std::current_exception();
                }
            });
        } catch (graphics::DeviceRemovedError const&) {
            throw;
        } catch (std::exception const& error) {
            finish_capture(origin, L"PNG export failed. " + wide(error.what()));
            core::log_format(core::LogLevel::Warning, "editor", "PNG export failed: {}", error.what());
        }
    }

    void record_capture(ViewportCapture& job, Clock::time_point now) {
        if (!job.renderer) {
            auto const& frame = job.refinement.options();
            job.renderer = std::make_shared<Renderer>(gpu_->device, shader_assets_, gpu_->resources, RendererLifetime::SubmissionOwned,
                                                      frame.ray_geometry_mode, frame.ray_build);
            job.renderer->set_capture_world(std::move(*job.world), {&frame, 1});
            job.world.reset();
            job.renderer->resize(static_cast<unsigned>(job.extent.cx), static_cast<unsigned>(job.extent.cy));
        }
        auto& renderer = *job.renderer;
        if (job.submission) {
            if (!gpu_->device.submission_complete(job.submission)) {
                if (now - job.last_progress >= std::chrono::seconds(30)) {
                    throw std::runtime_error(job.readback ? "The PNG readback did not finish within 30 seconds."
                                                          : "The converged PNG frame did not finish within 30 seconds.");
                }
                return;
            }
            if (job.readback) {
                return;
            }
            job.submission = 0;
            job.last_progress = now;
            job.refined = job.refinement.complete(renderer);
        }
        if (now - job.last_progress >= std::chrono::seconds(30)) {
            throw std::runtime_error("The converged PNG export could not submit work within 30 seconds.");
        }
        auto const& frame = job.refinement.options();
        if (!job.refined) {
            renderer.prepare(job.camera, frame);
            auto const pipelines = renderer.poll_pipelines(job.camera, frame);
            if (pipelines.state == PipelinePreparation::State::Failed) {
                throw std::runtime_error(std::string(pipelines.detail));
            }
            if (pipelines.state == PipelinePreparation::State::Pending) {
                return;
            }
        }
        if (!gpu_->device.try_begin_frame()) {
            return;
        }
        try {
            gpu_->device.retain_recording_owner(job.renderer);
            if (job.refined) {
                auto const preview = renderer.preview_texture();
                if (!preview.resource) {
                    throw std::logic_error("The converged PNG frame has no preview to read back.");
                }
                job.readback.emplace(gpu_->device.record_texture_readback(*preview.resource, PreviewTexture::state));
            } else {
                renderer.record(job.camera, frame);
            }
            gpu_->device.submit(false);
        } catch (...) {
            if (gpu_->device.is_recording()) {
                gpu_->device.cancel_recording();
            }
            throw;
        }
        job.submission = gpu_->device.last_submission();
        job.last_progress = Clock::now();
    }

    void choose_document_file() {
        auto path = context_window().select_document_file();
        if (path.empty()) {
            return;
        }
        if (assets::native_import_source_kind(path)) {
            choose_native_import(ImportRequest{.source = path});
            return;
        }

        auto const absolute = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
        auto       complete = [this, path = std::move(path)] { open(path); };
        if (!project_.owns(absolute)) {
            finish_before_project_change(std::move(complete));
        } else {
            complete();
        }
    }

    void set_transform_tool(TransformTool tool) {
        scene_view().terrain_sculpt = false;
        scene_view().navigation_tools = false;
        scene_view().transform_tool = tool;
        context_workspace().set_status({});
        sync_view();
        scene_runtime().viewport.invalidate_overlay();
        context_window().focus_scene();
    }

    void toggle_transform_option(Action action) {
        if (scene_view().transform_tool == TransformTool::Select) {
            return;
        }
        if (action == Action::ToggleTransformSpace) {
            local_transform_ = !local_transform_;
        } else {
            snap_transform_ = !snap_transform_;
        }
        context_workspace().set_transform_options(local_transform_, snap_transform_);
        context_workspace().set_status({});
        scene_runtime().viewport.invalidate_overlay();
        context_window().focus_scene();
    }

    EditorWindow* panel_window(DockPanel panel) const {
        auto const hosts = windows_.secondary();
        auto const found = std::ranges::find_if(hosts, [panel](auto const& host) { return !host->closing && host->panel == panel; });
        return found == hosts.end() ? nullptr : found->get();
    }

    HostId panel_source(EditorWindow const& panel) const {
        return windows_.secondary(panel.panel_source) ? panel.panel_source : main_document_host;
    }

    void sync_floating_panels() {
        std::bitset<5> panels;
        for (auto const& host : windows_.secondary()) {
            if (!host->closing && host->panel) {
                panels.set(static_cast<unsigned>(*host->panel));
            }
        }
        main_window().workspace.set_floating_panels(panels);
        for (auto const& host : windows_.secondary()) {
            if (!host->closing && host->role == WindowRole::Document) {
                host->workspace.set_floating_panels(panels);
            }
        }
    }

    void sync_graph_panels(HostId source) {
        HostScope const scope(context_host_, source);
        for (auto const& tool : windows_.secondary()) {
            if (tool->closing || !tool->panel || *tool->panel >= DockPanel::Content || panel_source(*tool) != source) {
                continue;
            }
            auto& workspace = tool->workspace;
            workspace.set_live_world(scene_runtime().viewport.play(), scene_runtime().viewport.simulation());
            if (scene_runtime().viewport.live()) {
                continue;
            }
            auto const* view = views_.find(views_.active(source));
            auto const  target = source_edit_target(view);
            workspace.set_source_edit_name(target ? document_name(*target) : L"");
            if (view && view->scene_state) {
                auto const& projection = graph_projection(*view);
                workspace.set_scene_instance_context(*projection.source, projection.resolved,
                                                     projection.source_edit ? projection.source_edit->placement : 0);
            } else {
                workspace.clear_scene_instance_context();
            }
            auto const& document = level_document();
            if (*tool->panel == DockPanel::Outliner) {
                workspace.set_scene(document, hidden_graph_entities(document, scene_view().hidden));
            } else {
                workspace.set_inspector(document, selection_index());
            }
        }
    }

    void update_floating_panel_bounds(EditorWindow const& host) {
        if (!host.closing && host.panel) {
            auto& current = preferences_.floating_panels[static_cast<unsigned>(*host.panel)];
            if (auto const bounds = host.window.bounds(); bounds && bounds != current) {
                current = bounds;
                save_preferences();
            }
        }
    }

    void detach_panel(DockPanel panel, HostId source, std::optional<core::Point> screen, std::optional<core::Rect> bounds = {}) {
        auto tool = windows_.create(gpu_->device, WindowRole::Panel);
        tool->panel = panel;
        tool->panel_source = source;
        tool->workspace.bind_panel(panel);
        bind_host(*tool);
        tool->workspace.set_native_assets(project_.session().database());
        tool->workspace.set_project_scenes(project_.scenes());
        tool->workspace.set_assets_busy(import_pending());
        tool->workspace.transfer_panel_state(panel, host_workspace(source));
        auto& detached = windows_.adopt(std::move(tool));
        if (panel == DockPanel::Diagnostics) {
            gpu_->diagnostics.action(DiagnosticsAction::RefreshCaptures);
        }
        sync_floating_panels();
        refresh_content_paths();
        sync_active_document();
        sync_graph_panels(source);
        detached.workspace.focus_panel_tab(panel);
        if (bounds) {
            detached.window.restore_bounds(*bounds);
        } else if (screen) {
            detached.window.place_near(*screen);
        }
        detached.window.show(activate_tool_windows_);
        update_floating_panel_bounds(detached);
    }

    void dock_panel(EditorWindow& panel, core::Point screen) {
        auto const kind = *panel.panel;
        if (windows_.panel_dock_target(kind, screen) && main_window().workspace.dock_panel(kind, screen)) {
            finish_panel_dock(panel);
        }
    }

    void finish_panel_dock(EditorWindow& panel) {
        auto&      main = main_window();
        auto const kind = *panel.panel;
        main.workspace.transfer_panel_state(kind, panel.workspace);
        preferences_.workspace = main.workspace.layout_preferences();
        preferences_.floating_panels[static_cast<unsigned>(kind)].reset();
        windows_.retire(panel);
        sync_floating_panels();
        main.workspace.focus_panel_tab(kind);
        main.window.show(activate_tool_windows_);
        save_preferences();
    }

    void open_settings(bool project_selected) {
        if (!preferences_view_) {
            preferences_view_ = Workspace::create_preferences_view(
                preferences_, [this] { enqueue_dialog_action([this] { return [this] { apply_pending_preferences(); }; }); });
        }
        auto const  key = project_.session().settings_document().value_or(DocumentKey{DocumentKind::ProjectSettings, {}});
        auto const  id = views_.open(key, false);
        auto const* view = views_.find(id);
        host_workspace(view->host).commit_pending_input();
        view->project_settings_state->storage = {};
        view->project_settings_state->storage_project = native_project() ? native_project()->path() : std::filesystem::path{};
        view->project_settings_state->project_selected = project_selected;
        activate_document(id);
        host_workspace(view->host).refresh_settings();
    }

    void set_view_output(int index, unsigned light_slot = 0, renderer::NormalComparison normal_comparison = {}) {
        if (!active_level_id() || !scene_runtime().viewport.available() || index < 0 || static_cast<std::size_t>(index) >= outputs.size()) {
            return;
        }
        auto const output = static_cast<Output>(index);
        auto&      viewport = scene_runtime().viewport;
        auto const previous = viewport.frame().output;
        auto const previous_comparison = viewport.frame().normal_comparison;
        auto const previous_renderer = viewport.diagnostics_id();
        viewport.set_output(level_document(), *project_.session().database(), scene_view(), output, light_slot, normal_comparison);
        if (previous_renderer != viewport.diagnostics_id() || previous_comparison != viewport.frame().normal_comparison)
            scene_runtime().completed_frame.reset();
        sync_outline(selection_index());
        if (previous != viewport.frame().output && core::log_enabled(core::LogLevel::Debug)) {
            core::log_format(core::LogLevel::Debug, "editor", "Viewport view: {}",
                             utf8(outputs[static_cast<std::size_t>(viewport.frame().output)].name));
        }
        context_workspace().set_status({});
        sync_view();
    }

    void play_scene(Action action) {
        auto& current = scene_runtime();
        if (current.viewport.playing()) {
            stop_play(current);
            return;
        }
        finish_open_gestures();
        auto const& authoring = project_.session();
        auto const* root = authoring.find_scene(active_level_id());
        if (!root || !root->document) {
            throw std::runtime_error("Play needs an open Scene.");
        }
        // Launch from the authored root. Source-edit projections, local hides and editor cameras are view state.
        bool const           walking = action == Action::PlaySceneWalking;
        bool const           player = walking || (action == Action::PlayScene && root->document->active_camera);
        auto const           mode = player ? runtime::SessionMode::PlayWithPlayer : runtime::SessionMode::PlayWithoutPlayer;
        runtime::PlayPreview preview(root->id, root->document, authoring.database(),
                                     renderer::render_extraction(authoring.settings().values), mode);
        if (walking) {
            preview.session().enable_collision_walk();
        }
        auto const observer = root->document->active_camera ? preview.session().world().camera : scene_view().camera;
        current.viewport.start_play(std::move(preview), observer);
        current.orbit.reset();
        current.completed_frame.reset();
        ++current.cadence_epoch;
        context_window().reset_scene_input();
        context_workspace().set_status(L"Play World is read-only. Open another viewport to edit the Scene.");
        sync_active_document();
    }

    void stop_play(SceneRuntime& current, std::wstring status = L"Play stopped.") {
        current.viewport.stop_play();
        current.completed_frame.reset();
        ++current.cadence_epoch;
        if (&current != &scene_runtime()) {
            return;
        }
        context_window().reset_scene_input();
        context_workspace().set_status(std::move(status));
        sync_active_document();
    }

    bool poll_play() {
        bool running = false;
        for (auto& [id, current] : scene_runtimes_) {
            if (!current.viewport.playing()) {
                continue;
            }
            auto const* view = views_.find(id);
            if (!view) {
                continue;
            }
            HostScope const scope(context_host_, view->host);
            auto&           host = host_window(view->host);
            bool const      active = views_.active(view->host) == id;
            diagnostics::instant("Play input poll", diagnostics::Category::Editor);
            std::wstring stop;
            try {
                if (current.viewport.poll_play(active ? host.window.viewport_size() : SIZE{}, host.window.dpi_scale())) {
                    auto const& frame = *current.viewport.play()->latest();
                    if (frame.close) {
                        stop = L"Play stopped.";
                    } else if (active && frame.reset_capture) {
                        host.workspace.cancel_input();
                        host.window.set_ui_capture(false);
                    }
                }
            } catch (std::exception const& error) {
                stop = L"Play stopped. " + wide(error.what());
            }
            if (!stop.empty()) {
                stop_play(current, std::move(stop));
            } else {
                running = true;
            }
        }
        return running;
    }

    void dispatch(Event const& event) {
        // A worker can finish between polling a Stop and dispatching it. A
        // second click in that same input batch must not start a new World.
        if ((event.action == Action::PlayScene || event.action == Action::ToggleSimulation) &&
            event.stop_live_world != scene_runtime().viewport.live()) {
            return;
        }
        if (actions_.transition() || ((!history_command(event.action) || scene_runtime().viewport.live()) &&
                                      !context_workspace().command_available(event.action, event.entity != 0))) {
            return;
        }
        if (event.action != Action::Save && event.action != Action::CancelCapture) {
            finish_move(false);
        }
        switch (event.action) {
            case Action::Open:
                context_workspace().show_open_menu([this](Action action) {
                    auto const request = history_request(action);
                    return request ? project_.session().preview_restore(request->direction, request->target, history_hint_documents)
                                   : scene::HistoryPreview{};
                });
                break;
            case Action::ProjectHistory:
                context_workspace().show_history([this](Action action) {
                    auto const request = history_request(action);
                    return request ? project_.session().history(request->direction, request->target) : std::vector<scene::HistoryPreview>{};
                });
                break;
            case Action::ContentActions:
                context_workspace().show_content_actions();
                break;
            case Action::DetachDocument:
                detach_document(views_.active(context_host_), std::nullopt);
                break;
            case Action::NewSceneViewport:
                open_scene_viewport(views_.active(context_host_));
                break;
            case Action::RedockDocument:
                dock_document(views_.active(context_host_));
                break;
            case Action::GeometryLab: {
                recording_.drain();
                auto& owner = context_window();
                owner.suspend_scene_input();
                begin_transition(context_host_);
                owner.set_enabled(false);
                try {
                    inspect_geometry_fixtures(owner, shader_assets_, gpu_->resources);
                } catch (...) {
                    end_transition();
                    owner.show();
                    throw;
                }
                end_transition();
                owner.show();
                break;
            }
            case Action::UiGallery:
                launch_gallery_();
                break;
            case Action::ToggleSimulation: {
                if (!active_level_id())
                    throw std::invalid_argument("Open a Scene to simulate.");
                finish_open_gestures();
                scene_runtime().walking.reset();
                scene_runtime().orbit.reset();
                auto& viewport = scene_runtime().viewport;
                viewport.toggle_simulation(level_document(), *project_.session().database(), scene_view(),
                                           renderer::render_extraction(project_.session().settings().values));
                context_window().reset_scene_input();
                context_workspace().set_status(viewport.simulating() ? L"Simulation is read-only. Open another viewport to edit the Scene."
                                                                     : L"");
                sync_active_document();
                break;
            }
            case Action::PlayScene:
            case Action::PlaySceneWalking:
            case Action::PlaySceneWithoutPlayer:
                play_scene(event.action);
                break;
            case Action::AddMenu:
                context_workspace().show_add_menu();
                break;
            case Action::ViewModeMenu:
                context_workspace().show_view_picker();
                break;
            case Action::RetryViewportPipelines:
                scene_runtime().viewport.retry_pipelines();
                break;
            case Action::ToggleViewportFocus:
                context_workspace().toggle_viewport_focus();
                break;
            case Action::ToggleWalking: {
                if (scene_view().preview_camera) {
                    break;
                }
                cancel_terrain_gesture();
                auto& runtime = scene_runtime();
                if (runtime.walking) {
                    runtime.walking.reset();
                    context_workspace().set_status(L"Walking stopped.");
                    break;
                }
                auto const*                      view = views_.find(views_.active(context_host_));
                auto const&                      document = *graph_projection(*view).level;
                physics::CharacterSettings const character_settings{};
                auto const                       eye = scene_view().camera.position;
                auto const                       eye_height = character_settings.height_m * .9F;
                auto const                       feet = XMFLOAT3{eye.x, eye.y - eye_height, eye.z};
                auto       world = std::make_unique<physics::PhysicsWorld>(document, *project_.session().database(), feet);
                auto const character = world->create_character(feet, character_settings);
                runtime.walking_character = character;
                runtime.walking_accumulator = 0.F;
                runtime.walking_eye_height = eye_height;
                runtime.walking = std::move(world);
                context_workspace().set_status(L"Walk: WASD to move along collision surfaces. Hold right mouse to look. Escape stops.");
                break;
            }
            case Action::SearchOutliner:
                context_workspace().search_outliner();
                break;
            case Action::SaveWorkspaceLayout:
                preferences_.workspace = context_workspace().layout_preferences();
                save_preferences();
                break;
            case Action::FrameSelection:
                if (!scene_runtime().viewport.live() && event.entity && selection_index({event.entity}) != no_selection) {
                    select({event.entity});
                }
                frame_selection();
                break;
            case Action::ToggleObjectVisibility:
            case Action::ShowAllObjects:
            case Action::ChooseParent:
            case Action::SetParent:
            case Action::DeleteObject:
            case Action::SelectObject:
            case Action::DuplicateObject:
            case Action::RenameObject:
                dispatch_graph_view(event);
                break;
            case Action::OpenFile:
                choose_document_file();
                break;
            case Action::ImportAssets:
                choose_native_import(ImportRequest{.destination = context_workspace().import_destination()});
                break;
            case Action::NewScene:
                new_level();
                break;
            case Action::ProjectScenes:
                context_workspace().show_project_levels(event.index != 0);
                break;
            case Action::ShowOutliner:
                context_workspace().show_asset_browser(false);
                break;
            case Action::ShowAssets:
                context_workspace().toggle_asset_browser();
                break;
            case Action::ToggleOutputLog:
                context_workspace().toggle_output_log();
                break;
            case Action::ToggleDiagnostics:
                context_workspace().toggle_diagnostics();
                break;
            case Action::Save:
                if (auto const target = edit_target(views_.find(views_.active(context_host_)))) {
                    save_document(*target, context_host_);
                }
                break;
            case Action::SaveAll:
                save_project();
                break;
            case Action::SaveAs:
                save_as(event.view);
                break;
            case Action::Close:
                if (!context_host_) {
                    finish_before_application_close();
                }
                break;
            case Action::Undo:
            case Action::UndoProject:
            case Action::Redo:
            case Action::RedoProject:
                restore(event);
                break;
            case Action::SelectTool:
                set_transform_tool(TransformTool::Select);
                break;
            case Action::MoveTool:
                set_transform_tool(TransformTool::Move);
                break;
            case Action::RotateTool:
                set_transform_tool(TransformTool::Rotate);
                break;
            case Action::ScaleTool:
                set_transform_tool(TransformTool::Scale);
                break;
            case Action::CombinedTool:
                set_transform_tool(TransformTool::Combined);
                break;
            case Action::ToggleTransformSpace:
            case Action::ToggleTransformSnap:
                toggle_transform_option(event.action);
                break;
            case Action::Capture:
            case Action::CaptureConverged:
                capture(event.action == Action::CaptureConverged);
                break;
            case Action::CaptureMenu:
                context_workspace().show_capture_menu(static_cast<bool>(viewport_capture_), experiment_.valid(), comparison_available());
                break;
            case Action::CompareRenderers:
                compare_renderers();
                break;
            case Action::OpenComparison:
                if (comparison_available()) {
                    context_window().open_document(last_experiment_);
                }
                break;
            case Action::OpenExperiments: {
                auto const folder = experiment_directory();
                std::filesystem::create_directories(folder);
                context_window().open_document(folder);
                break;
            }
            case Action::CancelCapture:
                if (viewport_capture_) {
                    finish_capture(viewport_capture_->host, L"Converged PNG export canceled.");
                }
                break;
            case Action::Inspector:
                context_workspace().show_inspector();
                break;
            case Action::Preferences:
                open_settings(false);
                break;
            case Action::ProjectSettings:
                open_settings(true);
                break;
            case Action::ResetWorkspaceLayout:
                preferences_.workspace = {};
                preferences_.floating_panels = {};
                main_window().workspace.restore_layout(preferences_.workspace);
                for (auto const& window : windows_.secondary()) {
                    if (!window->closing && window->panel) {
                        main_window().workspace.transfer_panel_state(*window->panel, window->workspace);
                        windows_.retire(*window);
                    } else if (!window->closing) {
                        window->workspace.restore_layout(preferences_.workspace);
                    }
                }
                sync_floating_panels();
                save_preferences();
                break;
            case Action::SetOutput:
                set_view_output(event.index, event.light_slot, event.normal_comparison);
                break;
            case Action::Bookmark:
                if (!scene_view().preview_camera) {
                    scene_view().bookmark = scene_view().camera;
                    context_workspace().set_status(L"Camera bookmarked.");
                }
                break;
            case Action::RestoreCamera:
            case Action::ResetCamera:
                set_viewport_camera(event.action == Action::RestoreCamera ? scene_view().bookmark
                                                                          : frame_scene_bounds(scene_runtime().viewport.world().bounds));
                break;
        }
    }

    void handle_keys() {
        for (unsigned index = 0U; index < std::min(viewport_outputs.size(), std::size_t{9ULL}); ++index) {
            bool const shifted = index < geometry_shortcuts.size() && context_window().take_key('1' + index, true);
            if (shifted || context_window().take_key('1' + index)) {
                dispatch_intent(Event{.action = Action::SetOutput,
                                      .index = static_cast<int>(shifted ? geometry_shortcuts[index] : viewport_outputs[index]),
                                      .view = views_.active(context_host_)},
                                context_host_);
            }
        }
        if (context_window().take_key(VK_ESCAPE)) {
            finish_move(true);
            if (active_level_id()) {
                if (scene_runtime().viewport.simulating()) {
                    dispatch({.action = Action::ToggleSimulation, .stop_live_world = true});
                    return;
                }
                set_camera_preview(0U);
                scene_runtime().walking.reset();
                if (navigation_job_ && navigation_job_->inputs.view == views_.active(context_host_)) {
                    navigation_job_->cancel();
                    sync_navigation(context_workspace(), true);
                }
            }
        }
    }

    std::optional<TerrainTarget> terrain_target(GraphProjection const& projection, scene::EntityTransforms const& transforms,
                                                scene::EntityId entity, bool foliage) const {
        auto const index = transforms.index(entity);
        if (!index || scene_runtime().viewport.is_hidden(*index)) {
            return std::nullopt;
        }
        if (projection.source_edit) {
            auto const* origin = scene::scene_origin(projection.resolved, entity);
            if (foliage || !origin || origin->instance != projection.source_edit->placement || origin->path.size() != 1) {
                return std::nullopt;
            }
        } else if (!scene::geometry_component(*projection.source, entity)) {
            return std::nullopt;
        }
        auto const* mesh = scene::geometry_component(projection.document, entity);
        auto const  data = mesh && mesh->visible ? scene::terrain_data(projection.document, *projection.catalog, entity) : nullptr;
        if (!data) {
            return std::nullopt;
        }
        TerrainTarget result{mesh->mesh, entity, {data, &*data->terrain}, {}};
        XMStoreFloat4x4(&result.transform, transforms.world(*index));
        return result;
    }

    static bool same_terrain_target(TerrainTarget const& first, TerrainTarget const& second) {
        return first.entity == second.entity && first.asset == second.asset && first.source == second.source &&
               std::ranges::equal(first.transform.m, second.transform.m,
                                  [](auto const& a, auto const& b) { return std::ranges::equal(a, b); });
    }

    void cancel_terrain_gesture() {
        auto& runtime = scene_runtime();
        if (runtime.terrain_cursor || runtime.terrain_gesture) {
            runtime.terrain_cursor.reset();
            runtime.terrain_gesture.reset();
            runtime.viewport.invalidate_overlay();
        }
        runtime.terrain_fill_meshes.clear();
    }

    std::optional<TerrainTarget> terrain_hit(GraphProjection const& projection, scene::EntityTransforms const& transforms,
                                             TerrainTarget const* captured, assets::TerrainBrushMode mode, ui::Point point, ui::Rect bounds,
                                             XMFLOAT3& local, XMFLOAT2& cursor) {
        if (!bounds.contains(point)) {
            return std::nullopt;
        }
        using enum assets::TerrainBrushMode;
        bool const                                     foliage = mode == Foliage || mode == EraseFoliage;
        bool const                                     fill = mode == Fill || mode == EraseFoliage;
        auto&                                          runtime = scene_runtime();
        auto const&                                    world_snapshot = runtime.viewport.world();
        std::unordered_set<scene::EntityId>            targets;
        std::vector<scene::EvaluatedStaticMeshSection> edit_surfaces;
        for (auto entity : projection.document.entities()) {
            // A sparse terrain grid is one sculptable surface. Independent placements never join the captured stroke.
            if ((captured && !scene::same_terrain_grid(projection.document, captured->entity, entity)) ||
                std::ranges::binary_search(world_snapshot.excluded_cells, entity)) {
                continue;
            }
            auto const target = terrain_target(projection, transforms, entity, foliage);
            if (!target) {
                continue;
            }
            targets.insert(entity);
            if (fill && !target->source->cutout_cells.empty()) {
                auto& backing = runtime.terrain_fill_meshes[entity];
                if (backing.source != target->source) {
                    auto terrain = *target->source;
                    terrain.cutout_cells.clear();
                    backing = {target->source, assets::build_terrain_mesh(terrain)};
                }
                edit_surfaces.push_back({.mesh = backing.mesh, .transform = target->transform, .material = {}, .bounds = {}, .id = entity});
            }
        }
        XMFLOAT3 world{};
        // The renderer-only preview leaves the fine picking surface frozen for the gesture.
        auto const hit =
            pick_terrain(runtime.viewport.pick_world(), scene_view().camera, {point.x - bounds.x - .5F, point.y - bounds.y - .5F},
                         {bounds.width, bounds.height}, targets, edit_surfaces, world);
        if (!hit) {
            return std::nullopt;
        }
        auto const target = terrain_target(projection, transforms, hit, foliage);
        auto const inverse = XMMatrixInverse(nullptr, XMLoadFloat4x4(&target->transform));
        auto const world_point = XMLoadFloat3(&world);
        XMStoreFloat3(&local, XMVector3TransformCoord(world_point, inverse));
        cursor = {local.x, local.z};
        if (captured && captured->entity != hit) {
            auto const captured_inverse = XMMatrixInverse(nullptr, XMLoadFloat4x4(&captured->transform));
            XMStoreFloat3(&local, XMVector3TransformCoord(world_point, captured_inverse));
        }
        return std::isfinite(local.x) && std::isfinite(local.y) && std::isfinite(local.z) ? target : std::nullopt;
    }

    static assets::TerrainBrushMode terrain_brush_mode(assets::TerrainBrushMode mode, ui::InputEvent const& event) {
        using enum assets::TerrainBrushMode;
        if (mode == Cut || mode == Fill) {
            return !event.control ? mode : mode == Cut ? Fill : Cut;
        }
        if (mode == Paint) {
            return event.control ? ErasePaint : Paint;
        }
        if (mode == Foliage) {
            return event.control ? EraseFoliage : Foliage;
        }
        if (event.shift) {
            return Smooth;
        }
        if (event.control && (mode == Raise || mode == Lower)) {
            return mode == Raise ? Lower : Raise;
        }
        return mode;
    }

    static scene::TerrainFoliageStroke terrain_foliage_edit(TerrainGesture const& stroke) {
        return {.terrain = stroke.target.entity,
                .mesh = stroke.foliage_mesh,
                .radius_m = stroke.brush.radius_m,
                .spacing_m = stroke.foliage_spacing_m,
                .erase = stroke.brush.mode == assets::TerrainBrushMode::EraseFoliage,
                .points = stroke.points,
                .breaks = stroke.breaks};
    }

    static scene::AssetEdit terrain_stroke_edit(TerrainGesture const& stroke) {
        return {.operation = scene::AssetOperation::SculptTerrain,
                .asset = stroke.target.asset,
                .entity = stroke.target.entity,
                .terrain_brush = stroke.brush,
                .terrain_stroke = stroke.points,
                .terrain_stroke_source = stroke.target.source,
                .terrain_stroke_breaks = stroke.breaks,
                .terrain_stroke_local = true};
    }

    void update_terrain_preview() {
        auto& runtime = scene_runtime();
        if (!runtime.terrain_gesture) {
            runtime.viewport.clear_edit_preview(std::exchange(runtime.terrain_preview_revision, 0));
            return;
        }
        auto& stroke = *runtime.terrain_gesture;
        if (!std::exchange(stroke.pending, false)) {
            return;
        }
        try {
            if (stroke.points.empty()) {
                runtime.viewport.clear_edit_preview(std::exchange(runtime.terrain_preview_revision, 0));
                stroke.preview.reset();
                return;
            }
            if (stroke.foliage_mesh) {
                auto        level = level_document();
                auto const& database = *project_.session().database();
                if (scene::edit_terrain_foliage(level, database, terrain_foliage_edit(stroke))) {
                    runtime.viewport.set_edit_preview(level, database, scene_view().hidden, ++asset_drag_revision_);
                    runtime.terrain_preview_revision = asset_drag_revision_;
                    stroke.preview = stroke.target.source;
                } else {
                    runtime.viewport.clear_edit_preview(std::exchange(runtime.terrain_preview_revision, 0));
                    stroke.preview.reset();
                }
                return;
            }
            auto       database = *project_.session().database();
            auto       level = level_document();
            auto const changed = scene::edit_terrain_regions(level, database, terrain_stroke_edit(stroke));
            if (changed.changed) {
                auto const data = scene::terrain_data(level, database, stroke.target.entity);
                runtime.viewport.set_edit_preview(level, database, scene_view().hidden, ++asset_drag_revision_);
                runtime.terrain_preview_revision = asset_drag_revision_;
                stroke.preview = {data, &*data->terrain};
            } else {
                runtime.viewport.clear_edit_preview(std::exchange(runtime.terrain_preview_revision, 0));
                stroke.preview.reset();
            }
        } catch (std::exception const& error) {
            cancel_terrain_gesture();
            runtime.viewport.clear_edit_preview(std::exchange(runtime.terrain_preview_revision, 0));
            context_workspace().set_status(wide(error.what()));
        }
    }

    bool begin_terrain_stroke(TerrainTarget const& target, assets::TerrainBrush brush, XMFLOAT3 local, bool sample_height) {
        using enum assets::TerrainBrushMode;
        if (sample_height) {
            scene_view().terrain_brush.target_height_m = local.y;
            return false;
        }
        if (brush.mode == Slope) {
            assets::TerrainStrokePoint const anchor{local.x, local.z};
            brush.slope = assets::TerrainSlope{.start = anchor, .end = anchor, .start_height_m = local.y, .end_height_m = local.y};
        }
        bool const foliage = brush.mode == Foliage || brush.mode == EraseFoliage;
        if (foliage && !scene_view().foliage_mesh) {
            context_workspace().set_status(L"Choose a foliage mesh before painting.");
            return false;
        }
        auto& captured = scene_runtime().terrain_gesture.emplace(target, brush);
        if (foliage) {
            captured.foliage_mesh = scene_view().foliage_mesh;
            captured.foliage_spacing_m = scene_view().foliage_spacing_m;
        }
        return true;
    }

    static void append_terrain_sample(TerrainGesture& stroke, std::optional<XMFLOAT3> local) {
        if (!local) {
            stroke.gap = true;
            return;
        }
        assets::TerrainStrokePoint const point{local->x, local->z};
        if (auto& slope = stroke.brush.slope) {
            if (slope->end != point) {
                slope->end = point;
                slope->end_height_m = local->y;
                stroke.points.clear();
                if (slope->start != point) {
                    stroke.points.assign({slope->start, point});
                }
                stroke.pending = true;
            }
            return;
        }
        if (stroke.points.empty() || stroke.gap || stroke.points.back() != point) {
            if (std::exchange(stroke.gap, false)) {
                stroke.breaks.push_back(stroke.points.size());
            }
            stroke.points.push_back(point);
            stroke.pending = true;
        }
    }

    void queue_terrain_stroke(TerrainGesture completed) {
        if (completed.points.empty()) {
            return;
        }
        auto const id = views_.active(context_host_);
        actions_.push(context_host_, project_.generation(), Continuation{[this, id, completed = std::move(completed)] {
                          if (!accepts_source(id, context_host_) || scene_runtime().viewport.live()) {
                              return;
                          }
                          auto const& view = *views_.find(id);
                          auto const& projection = graph_projection(view);
                          auto const  target = terrain_target(projection, scene::EntityTransforms(projection.document),
                                                              completed.target.entity, static_cast<bool>(completed.foliage_mesh));
                          if (!target || !same_terrain_target(*target, completed.target)) {
                              return;
                          }
                          auto       level = projection.document;
                          auto       catalog = *projection.catalog;
                          bool const changed = completed.foliage_mesh
                                                   ? scene::edit_terrain_foliage(level, catalog, terrain_foliage_edit(completed))
                                                   : scene::edit_terrain_regions(level, catalog, terrain_stroke_edit(completed)).changed;
                          if (changed) {
                              change(level, {scene_view().document->primary()});
                          }
                      }},
                      false);
    }

    ui::InputReply viewport_pointer(ui::InputEvent const& event, ui::Rect bounds) {
        using enum ui::InputReply;
        using enum ui::InputType;
        auto& runtime = scene_runtime();
        auto& inspector = scene_view().path_inspector;
        if (inspector.armed && event.type == PointerDown && event.button == ui::PointerButton::Left && bounds.contains(event.position)) {
            inspector.pick((event.position.x - bounds.x) / bounds.width, (event.position.y - bounds.y) / bounds.height);
            runtime.viewport.request_sample();
            return Handled;
        }
        auto&      orbit = runtime.orbit;
        bool const middle = event.button == ui::PointerButton::Middle;
        if (event.type == PointerCancel || (middle && event.type == PointerUp)) {
            if (orbit) {
                orbit.reset();
                return Release;
            }
        }
        if (!actions_.transition() && !scene_view().preview_camera && !runtime.walking && runtime.viewport.available() &&
            !runtime.viewport.failed() && !runtime.gesture && !runtime.terrain_gesture &&
            runtime.viewport.frame().output != Output::ShadowMap) {
            auto camera = scene_view().camera;
            if (event.type == Wheel) {
                bool const speed = context_window().mouse_look_active();
                auto const next = scroll_camera(camera, preferences_.camera_speed_mps, event.wheel, event.wheel_horizontal, speed);
                if (speed) {
                    preferences_.camera_speed_mps = next;
                    context_workspace().set_status(std::format(L"Camera speed {:.4g} m/s", next));
                } else
                    set_viewport_camera(camera, false);
                return Handled;
            }
            if (orbit && event.type == PointerMove) {
                auto const last = std::exchange(orbit->last, event.position);
                orbit_camera(camera, orbit->pivot, (event.position.x - last.x) * .0035F, (last.y - event.position.y) * .0035F);
                set_viewport_camera(camera, false);
                return Handled;
            }
            if (middle && event.type == PointerDown && !context_window().mouse_look_active()) {
                XMFLOAT3 pivot{};
                if (auto const& box = runtime.viewport.selection_bounds(); box)
                    XMStoreFloat3(&pivot, (XMLoadFloat3(&box->min) + XMLoadFloat3(&box->max)) * .5F);
                else if (!pick_object(runtime.viewport.pick_world(), camera, event.position.x - bounds.x, event.position.y - bounds.y,
                                      bounds.width, bounds.height, nullptr, &pivot))
                    XMStoreFloat3(&pivot, XMLoadFloat3(&camera.position) + camera.forward() * preferences_.camera_speed_mps);
                orbit = SceneRuntime::Orbit{event.position, pivot};
                return Capture;
            }
        }
        if (scene_runtime().viewport.simulating() || !scene_view().terrain_sculpt)
            return Ignored;
        return terrain_pointer(event, bounds);
    }

    ui::InputReply terrain_pointer(ui::InputEvent const& event, ui::Rect bounds) {
        using enum ui::InputReply;
        using enum ui::InputType;
        using enum assets::TerrainBrushMode;
        auto& runtime = scene_runtime();
        if (event.type == PointerCancel) {
            cancel_terrain_gesture();
            return Release;
        }
        if (event.type == PointerLeave) {
            runtime.terrain_cursor.reset();
            runtime.viewport.invalidate_overlay();
            return Ignored;
        }
        bool const begin = event.type == PointerDown && event.button == ui::PointerButton::Left;
        bool const end = event.type == PointerUp && event.button == ui::PointerButton::Left && runtime.terrain_gesture;
        if ((!begin && !end && event.type != PointerMove) || actions_.transition() || !scene_view().terrain_sculpt) {
            return Ignored;
        }
        if (!active_level_id() || scene_view().preview_camera || runtime.walking || runtime.viewport.simulating() ||
            runtime.viewport.failed() || runtime.viewport.frame().output == Output::ShadowMap) {
            cancel_terrain_gesture();
            return end ? Release : begin ? Handled : Ignored;
        }
        auto& stroke = runtime.terrain_gesture;
        auto  brush = stroke ? stroke->brush : scene_view().terrain_brush;
        if (!stroke) {
            brush.mode = terrain_brush_mode(brush.mode, event);
        }
        std::optional<TerrainTarget> target;
        std::optional<XMFLOAT3>      local;
        XMFLOAT2                     cursor_position{};
        try {
            auto const&                   projection = graph_projection(*views_.find(views_.active(context_host_)));
            scene::EntityTransforms const transforms(projection.document);
            if (stroke) {
                auto const current =
                    terrain_target(projection, transforms, stroke->target.entity, brush.mode == Foliage || brush.mode == EraseFoliage);
                if (!current || !same_terrain_target(*current, stroke->target)) {
                    cancel_terrain_gesture();
                    return Release;
                }
            }
            XMFLOAT3 position{};
            target = terrain_hit(projection, transforms, stroke ? &stroke->target : nullptr, brush.mode, event.position, bounds, position,
                                 cursor_position);
            if (target) {
                local = position;
            }
        } catch (std::exception const& error) {
            cancel_terrain_gesture();
            context_workspace().set_status(wide(error.what()));
            return Release;
        }
        bool const includes_cutouts = brush.mode == Cut || brush.mode == Fill || brush.mode == EraseFoliage;
        auto const cursor = local ? std::optional{TerrainCursor{*target, cursor_position, includes_cutouts}} : std::nullopt;
        if (cursor || runtime.terrain_cursor) {
            runtime.terrain_cursor = cursor;
            runtime.viewport.invalidate_overlay();
        }
        bool const sample_height = event.control && scene_view().terrain_brush.mode == Flatten;
        if (begin && (!local || !begin_terrain_stroke(*target, brush, *local, sample_height))) {
            return Handled;
        }
        if (stroke) {
            append_terrain_sample(*stroke, local);
        }
        if (end) {
            auto completed = std::move(*stroke);
            stroke.reset();
            queue_terrain_stroke(std::move(completed));
            runtime.viewport.invalidate_overlay();
            return Release;
        }
        return begin ? Capture : stroke ? Handled : Ignored;
    }

    bool update_camera(float const seconds) {
        auto const  mouse = context_window().take_mouse_delta();
        auto const* focus = context_workspace().semantic_tree().focused();
        if (!active_level_id() || scene_view().preview_camera || scene_runtime().viewport.failed() ||
            (focus && focus->role == ui::Role::TextField)) {
            return false;
        }
        auto const key_axis = [this](int const positive, int const negative) {
            return (context_window().down(positive) ? 1.0F : 0.0F) - (context_window().down(negative) ? 1.0F : 0.0F);
        };
        float const forward = key_axis('W', 'S');
        float const right = key_axis('D', 'A');
        float const up = key_axis('E', 'Q');
        auto&       runtime = scene_runtime();
        if (runtime.walking) {
            auto& camera = scene_view().camera;
            camera.turn(static_cast<float>(mouse.x) * .0035F, static_cast<float>(-mouse.y) * .0035F);
            float const    length = std::hypot(forward, right);
            float const    speed = 3.F / std::max(1.F, length);
            XMFLOAT3 const velocity{(std::sin(camera.yaw) * forward + std::cos(camera.yaw) * right) * speed, 0.F,
                                    (std::cos(camera.yaw) * forward - std::sin(camera.yaw) * right) * speed};
            runtime.walking->set_character_velocity(runtime.walking_character, velocity);
            runtime.walking_accumulator = std::min(runtime.walking_accumulator + seconds, .25F);
            constexpr float tick = 1.F / 60.F;
            while (runtime.walking_accumulator >= tick) {
                runtime.walking->step(tick);
                runtime.walking_accumulator -= tick;
            }
            auto const feet = runtime.walking->character_position(runtime.walking_character);
            runtime.walking->update_streaming(feet);
            camera.position = {feet.x, feet.y + runtime.walking_eye_height, feet.z};
            return true;
        }
        if (scene_runtime().gesture || scene_runtime().terrain_gesture ||
            (mouse.x == 0 && mouse.y == 0 && forward == 0.0F && right == 0.0F && up == 0.0F)) {
            return false;
        }
        float const speed = preferences_.camera_speed_mps * (seconds * (context_window().down(VK_SHIFT) ? 3.0F : 1.0F));
        scene_view().camera.turn(static_cast<float>(mouse.x) * 0.0035F, static_cast<float>(-mouse.y) * 0.0035F);
        scene_view().camera.move(forward * speed, right * speed, up * speed);
        return true;
    }

    void handle_pointer(platform::PointerEvent event, SIZE size) {
        if (!active_level_id() || scene_view().preview_camera || scene_runtime().viewport.failed()) {
            return;
        }
        if (scene_runtime().walking)
            return;
        XMFLOAT2 const pixel{static_cast<float>(event.point.x), static_cast<float>(event.point.y)};
        XMFLOAT2 const viewport{static_cast<float>(size.cx), static_cast<float>(size.cy)};
        if (event.phase == PointerPhase::Cancel) {
            finish_move(true);
        } else if (event.phase == PointerPhase::Press) {
            if (scene_runtime().viewport.frame().output == Output::ShadowMap) {
                context_workspace().set_status(L"The shadow map uses the light's view. Select objects in the Outliner.");
                return;
            }
            if (auto const gizmo = viewport_gizmo(viewport)) {
                auto& runtime = scene_runtime();
                runtime.gesture = LevelTransformGesture::begin(level_document(), scene_view().document->primary(), *runtime.selection_world,
                                                               *gizmo, scene_view().camera, pixel, viewport, scene_view().transform_tool);
                if (runtime.gesture) {
                    runtime.viewport.invalidate_overlay();
                    return;
                }
            }
            auto const picked =
                pick_object(scene_runtime().viewport.pick_world(), scene_view().camera, pixel.x, pixel.y, viewport.x, viewport.y);
            if (auto const& simulation = scene_runtime().viewport.simulation()) {
                simulation->inspect(picked);
                return;
            }
            select({picked});
            if (scene_view().transform_tool == TransformTool::Move) {
                if (auto const gizmo = viewport_gizmo(viewport)) {
                    auto& runtime = scene_runtime();
                    runtime.gesture =
                        LevelTransformGesture::begin_plane(level_document(), scene_view().document->primary(), *runtime.selection_world,
                                                           *gizmo, scene_view().camera, pixel, viewport);
                    if (runtime.gesture) {
                        runtime.viewport.invalidate_overlay();
                    }
                }
            }
        } else if (scene_runtime().gesture) {
            update_move(pixel, viewport);
            if (event.phase == PointerPhase::Release) {
                finish_move(false);
            }
        }
    }

    void update_move(XMFLOAT2 pixel, XMFLOAT2 viewport) {
        auto& runtime = scene_runtime();
        try {
            auto next = runtime.gesture.update(scene_view().camera, pixel, viewport, snap_transform_, local_transform_);
            if (!next) {
                return;
            }
            auto const id = next->entity;
            auto const index = selection_index({id});
            if (index < 0) {
                return;
            }
            auto const [axis, tool, delta, world, factor] = std::tuple{next->axis, next->tool, next->delta, next->world, next->factor};
            runtime.gesture.accept(std::move(*next));
            context_workspace().update_drag(level_document().record_at(index), level_dirty());
            try {
                auto const& initial = graph_projection(*views_.find(views_.active(context_host_))).document;
                if (runtime.staged_transform || !scene::same_render_inputs(initial, level_document())) {
                    bool const move = tool == TransformTool::Move;
                    if (!runtime.staged_transform || !move ||
                        !runtime.viewport.translate_gesture(level_document(), *project_.session().database(), id)) {
                        runtime.viewport.stage(level_document(), *project_.session().database(), scene_view(), runtime.viewport.frame());
                        if (move)
                            runtime.viewport.translate_gesture(level_document(), *project_.session().database(), id);
                    }
                    runtime.staged_transform = true;
                } else {
                    runtime.viewport.invalidate_overlay();
                }
            } catch (std::exception const& error) {
                context_workspace().set_status(L"Transform preview update failed. " + wide(error.what()));
                return;
            }
            sync_outline(index);
            auto const* const mode = local_transform_ ? L"Local" : L"World";
            auto const        handle = axis ? std::wstring(1ULL, L"XYZ"[*axis]) : tool == TransformTool::Move ? L"XZ" : L"XYZ";
            if (tool == TransformTool::Move) {
                auto const format = [unit = preferences_.distance_unit](float const meters) {
                    return format_display_distance(meters, unit) + L" " + wide(distance_unit_names[static_cast<std::size_t>(unit)]);
                };
                context_workspace().set_status(std::format(L"{} {}    World position  X {}   Y {}   Z {}", mode, handle, format(world.x),
                                                           format(world.y), format(world.z)));
            } else if (tool == TransformTool::Rotate) {
                context_workspace().set_status(std::format(L"{} {}    Rotate {:.2f}°", mode, handle, delta.x));
            } else {
                context_workspace().set_status(std::format(L"{} {}    Scale {:.3g}×", mode, handle, factor));
            }
        } catch (std::exception const& error) {
            context_workspace().set_status(wide(error.what()));
        }
    }

    void finish_gestures(std::optional<ViewId> only_view, bool cancel) {
        if (finishing_gestures_) {
            return;
        }
        finishing_gestures_ = true;
        struct ResetFinishing {
            bool& flag;
            ~ResetFinishing() { flag = false; }
        } const reset{finishing_gestures_};
        struct FinishedGesture {
            ViewId                       view;
            HostId                       host;
            DocumentKey                  key;
            bool                         changed;
            std::optional<SceneDocument> level{};

            std::optional<DocumentKey> source{};
        };
        std::vector<FinishedGesture> finished;
        // Convert every preview against its original projection before any source asset is published.
        for (auto const& view : views_.ordered()) {
            if (!view.scene_state || views_.active(view.host) != view.id || (only_view && view.id != *only_view)) {
                continue;
            }
            HostScope const scope(context_host_, view.host);
            if (cancel) {
                cancel_terrain_gesture();
            }
            auto& gesture = scene_runtime().gesture;
            if (!gesture) {
                continue;
            }
            FinishedGesture next{.view = view.id, .host = view.host, .key = view.document, .changed = gesture.changed()};
            auto            document = gesture.finish(cancel);
            context_workspace().set_status({});
            try {
                if (document && (next.source = source_edit_target(&view))) {
                    next.level = source_context_draft(view, *document);
                } else if (document && view.document.kind == DocumentKind::Scene) {
                    next.level = authored_level_edit(*document);
                }
            } catch (std::exception const& error) {
                next.level.reset();

                context_workspace().set_status(wide(error.what()));
            }
            finished.push_back(std::move(next));
        }
        for (auto& result : finished) {
            auto const* view = views_.find(result.view);
            if (!view || view->host != result.host || views_.active(result.host) != result.view) {
                continue;
            }
            HostScope const scope(context_host_, result.host);

            try {
                if (result.level && result.source) {
                    publish_source_edit(result.source->id, std::move(*result.level), *project_.session().database());

                } else if (result.level) {
                    auto const edited = project_.session().commit(
                        {.scene = result.key.id, .document = std::move(*result.level), .label = "Transform entity"});
                    sync_edited_catalog(edited);
                    invalidate_scene_views(edited);
                }
            } catch (std::exception const& error) {
                context_workspace().set_status(wide(error.what()));
            }
            bool const staged = std::exchange(scene_runtime().staged_transform, false);
            if (staged)
                scene_runtime().viewport.invalidate_publication();
            if (result.changed && result.key.kind == DocumentKind::Scene) {
                sync_active_document();
            } else {
                sync_document();
            }
            scene_runtime().viewport.invalidate_overlay();
        }
    }

    void finish_open_gestures() { finish_gestures(std::nullopt, false); }

    void finish_move(bool const cancel) {
        cancel_terrain_gesture();
        if (!scene_runtime().gesture) {
            return;
        }
        if (!cancel && !active_level_id()) {
            finish_open_gestures();
        } else {
            finish_gestures(views_.active(context_host_), cancel);
        }
    }

    std::filesystem::path              shader_assets_;
    bool                               validation_;
    EditorMode                         mode_;
    std::unique_ptr<EditorGraphics>    gpu_;
    EditorWindows                      windows_;
    std::shared_ptr<ViewportCapture>   viewport_capture_;
    std::future<std::filesystem::path> experiment_;
    std::uint64_t                      experiment_generation_ = 0;
    std::uint64_t                      comparison_generation_ = 0;
    HostId                             experiment_host_ = main_document_host;
    std::filesystem::path              last_experiment_;
    std::filesystem::path              scripted_experiments_;
    // Keep only the last Scene's capabilities after inactive view resources retire.
    std::optional<renderer::FrameAvailability>                        last_scene_availability_;
    std::uint64_t                                                     completion_cursor_ = 0;
    std::uint64_t                                                     update_id_ = 0;
    double                                                            raw_delta_seconds_ = 0;
    bool                                                              activate_tool_windows_ = true;
    EditorActionQueue                                                 actions_;
    EditorProject                                                     project_;
    std::unordered_map<ViewId, std::shared_ptr<AssetDocumentPreview>> document_previews_;
    std::unordered_map<ViewId, Clock::time_point>                     inactive_views_;
    std::shared_ptr<Workspace::PreferencesView>                       preferences_view_;
    HostId                                                            context_host_ = main_document_host;
    std::unordered_map<ViewId, SceneRuntime>                          scene_runtimes_;
    mutable std::unordered_map<ViewId, GraphProjection>               graph_projections_;
    SceneRuntime                                                      empty_scene_runtime_;
    DocumentViews                                                     views_;
    SceneDocumentViewState                                            empty_scene_view_;
    std::vector<BatchRead>                                            batch_reads_;
    bool                                                              cancel_batch_ = false;
    bool                                                              inspecting_import_ = false;
    bool                                                              cancel_inspection_ = false;
    AssetImport::RetiredReads                                         retired_reads_;
    AssetImport                                                       asset_import_;
    std::optional<ImportBatch>                                        import_batch_;
    std::deque<FileImport>                                            content_imports_;
    std::unique_ptr<NormalComparisonJob>                              normal_comparison_;
    std::unique_ptr<NavigationJob>                                    navigation_job_;
    HostId                                                            import_host_ = main_document_host;
    std::shared_ptr<ImportDraft>                                      resolution_;
    bool                                                              replace_hierarchy_ = false;
    Clock::time_point                                                 progress_due_{};
    struct ImportWork {
        scene::ProjectAuthoringSession stage;
        scene::AssetCatalog            baseline;
        unsigned                       retries{};
        bool                           accepting = false;
        AssetImport                    reader;
        std::vector<BatchRead>         batch;
        std::uint64_t                  generation{};
        std::atomic_size_t             progress{};
    };
    std::optional<std::size_t>                 shown_progress_;
    std::shared_ptr<ImportWork>                preparing_;
    std::future<ImportPublication>             writer_;
    std::future<EditorProject::Saved>          saving_;
    ImportPublication                          pending_publication_;
    scene::ProjectAuthoringSession::SaveTicket active_save_ticket_;
    std::deque<PendingSave>                    save_queue_;
    Continuation                               after_save_;
    EditorPreferences                          preferences_;
    std::filesystem::path                      preferences_path_;
    bool                                       local_transform_ = false;
    bool                                       snap_transform_ = false;
    bool                                       finishing_gestures_ = false;
    std::optional<AssetEvent>                  asset_drag_hover_;
    std::optional<AssetEvent>                  property_drag_hover_;
    std::optional<AssetDragScene>              asset_drag_scene_;
    std::uint64_t                              asset_drag_revision_ = 0;
    std::atomic<bool>                          closed_{false};
    bool                                       no_ao_override_ = false;
    bool                                       remember_projects_ = true;
    std::function<void()>                      launch_gallery_;

    bool                                                                         thumbnails_changed_ = false;
    std::unordered_map<assets::AssetId, AssetPreviewStatus, assets::AssetIdHash> thumbnail_status_;
    std::vector<std::shared_ptr<SceneViewport::RenderView>>                      retained_views_;
    std::vector<std::shared_ptr<AssetDocumentPreview>>                           retained_previews_;
    std::weak_ptr<SceneViewport::RenderView>                                     focused_view_;
    std::vector<std::function<void()>>                                           batch_;
    std::size_t                                                                  batch_cursor_ = 0;
    bool                                                                         main_presented_ = false, main_rendered_ = false;
    platform::WindowWorker                                                       recording_{"Editor render"};
};
} // namespace

void run(std::filesystem::path const& assets, std::filesystem::path const& scene, bool const validation, bool const ambient_occlusion,
         std::filesystem::path const& ui_script, std::function<void()> launch_gallery, StartupProgress startup) {
    if (startup) {
        startup(StartupStage::GraphicsDevice);
    }
    Editor(assets, scene, validation, ambient_occlusion, ui_script.empty() ? EditorMode::Interactive : EditorMode::Scripted,
           std::move(launch_gallery), startup)
        .run(ui_script, startup);
}
} // namespace tajs::editor

#ifdef TAJS_WITH_NATIVE_TESTS
void tajs::test::run_viewport_editor(std::filesystem::path const& shaders, std::filesystem::path const& project,
                                     ViewportProbe const& probe) {
    editor::Editor host(shaders, project, false, false, editor::EditorMode::Transient, {}, {});
    host.viewport_probe_ = &probe;
    host.run({}, {});
}

void tajs::test::run_recovery_editor(std::filesystem::path const& shaders, std::filesystem::path const& project, RecoveryProbe& probe) {
    editor::Editor host(shaders, project, false, true, editor::EditorMode::Transient, {}, {});
    host.recovery_probe_ = &probe;
    host.run({}, {});
}
#endif
