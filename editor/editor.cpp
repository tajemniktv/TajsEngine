#include "editor/editor.h"

#include "editor/asset_thumbnails.h"
#include "editor/editor_commands.h"
#include "editor/editor_shortcuts.h"
#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "editor/transform_gizmo.h"
#include "editor/ui_script.h"
#include "editor/workspace.h"
#include "engine/assets/gltf.h"
#include "engine/assets/native_import.h"
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/png.h"
#include "engine/platform/system_utilization.h"
#include "engine/platform/ui_automation.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/authoring.h"
#include "engine/scene/authoring_history.h"
#include "engine/scene/components.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/native_project.h"
#include "engine/scene/project_authoring.h"
#include "engine/scene/units.h"
#include "engine/ui/d3d12_compositor.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <variant>

namespace tajs::editor
    {
    namespace
        {
        using namespace renderer;
        using namespace DirectX;
        using platform::PointerPhase;
        using scene::Bounds;
        using scene::Camera;
        using scene::LevelDocument;
        using scene::SceneObject;

        using Selection = scene::AuthoringSelection;
        using Edit      = scene::AuthoringSnapshot;

        struct PlaneDrag
            {
            XMFLOAT3 start;
            XMFLOAT3 normal;
            XMFLOAT3 x;
            XMFLOAT3 z;
            };

        struct UniformScaleDrag
            {
            float start_y;
            };

        using DragConstraint = std::variant <PlaneDrag, AxisDrag, RotationDrag, UniformScaleDrag>;

        struct Move
            {
            Edit            before;
            scene::EntityId entity;
            DragConstraint  constraint;
            XMFLOAT3        object_start;
            XMFLOAT4X4      world_start;
            float           span_m;
            XMFLOAT3        last_delta{};
            bool            changed = false;

            [[nodiscard]] std::optional <unsigned> active_axis() const
                {
                if (auto const * axis = std::get_if <AxisDrag>(&constraint))
                    {
                    return axis -> axis;
                    }
                if (auto const * rotation = std::get_if <RotationDrag>(&constraint))
                    {
                    return rotation -> axis;
                    }
                return std::nullopt;
                }
            };

        bool distinct_drag_delta(XMFLOAT3 a, XMFLOAT3 b)
            {
            return std::abs(a . x - b . x) + std::abs(a . y - b . y) + std::abs(a . z - b . z) > 0.0001F;
            }

        struct PendingNativeImport
            {
            std::filesystem::path                    source;
            assets::NativeImportOptions              options;
            std::uint64_t                            scene_session;
            bool                                     use_as_environment;
            std::future <assets::NativeImportSource> result;
            };

        float number_from(std::wstring_view const text, float magnitude_limit = 10'000.0F)
            {
            auto const value = utf8(text);
            auto const start = value . find_first_not_of(" \t");
            auto const end   = value . find_last_not_of(" \t");
            if (start == std::string::npos)
                {
                throw std::runtime_error("Enter a number for this field.");
                }
            char const * first = value . data() + start;
            char const * last  = value . data() + end + 1;
            if (*first == '+')
                {
                ++first;
                }
            float      result = 0.0F;
            if (auto const parsed = std::from_chars(first, last, result);
                parsed . ec != std::errc{} || parsed . ptr != last || !std::isfinite(result))
                {
                throw std::runtime_error("Enter a finite number for this field.");
                }
            if (std::abs(result) > magnitude_limit)
                {
                throw std::runtime_error(std::format("Enter a number between {} and {}.", -magnitude_limit, magnitude_limit));
                }
            return result;
            }


        class Editor
            {
            public:
                Editor(
                        std::filesystem::path const & assets,
                        std::filesystem::path const & scene,
                        bool const                    warp,
                        bool const                    validation,
                        bool const                    ambient_occlusion
                        )
                    : window_(nullptr),
                      workspace_(window_),
                      automation_(window_ . handle()),
                      graphics_(window_ . handle(), warp, validation),
                      utilization_(warp ? std::nullopt : std::optional{graphics_ . native() . GetAdapterLuid()}),
                      renderer_(graphics_, assets),
                      compositor_(graphics_, assets),
                      no_ao_override_(!ambient_occlusion)
                    {
                    window_ . set_handler(
                                          [this](UINT message, WPARAM wparam, LPARAM lparam) -> std::optional <LRESULT>
                                              {
                                              if (message == WM_GETOBJECT)
                                                  {
                                                  if (auto const result = automation_ .
                                                          object(wparam, lparam, workspace_ . semantic_tree()))
                                                      {
                                                      return result;
                                                      }
                                                  }
                                              if (message == platform::UiAutomation::action_message)
                                                  {
                                                  automation_ . perform_pending(workspace_ . semantic_tree());
                                                  return 0;
                                                  }
                                              if (message == WM_CLOSE)
                                                  {
                                                  window_events_ . push_back({.action = Action::Close});
                                                  return 0;
                                                  }
                                              if (message == WM_COMMAND && HIWORD(wparam) == 1)
                                                  {
                                                  auto const   action = static_cast <Action>(LOWORD(wparam));
                                                  auto const * focus  = workspace_ . semantic_tree() . focused();
                                                  if (focus && focus -> role == ui::Role::TextField && (
                                                          action == Action::Undo || action == Action::Redo))
                                                      {
                                                      ui::InputEvent edit_key{.type = ui::InputType::KeyDown, .position = {}};
                                                      edit_key . key     = static_cast <std::uint32_t>(action == Action::Undo ? L'Z' : L'Y');
                                                      edit_key . control = true;
                                                      workspace_ . input(edit_key);
                                                      }
                                                  else
                                                      {
                                                      window_events_ . push_back({.action = action});
                                                      }
                                                  return 0;
                                                  }
                                              return std::nullopt;
                                              }
                                         );
                    auto shortcuts = editor_accelerators();
                    window_ . set_shortcuts(shortcuts);
                    window_ . set_ui_input(
                                           [this](ui::InputEvent const & event)
                                               {
                                               bool const handled = workspace_ . input(event);
                                               window_ . set_ui_capture(workspace_ . input_captured());
                                               return handled;
                                               },
                                           [this](POINT point) { return workspace_ . viewport_interactive(dip_point(point)); },
                                           [this] { return workspace_ . text_caret(); }
                                          );
                    window_ . use_client_caption(
                                                 [this](POINT point)
                                                     {
                                                     auto const position = dip_point(point);
                                                     return workspace_ . caption_interactive(position);
                                                     },
                                                 [this](POINT point) { return workspace_ . caption_maximize(dip_point(point)); }
                                                );
                    std::wstring preference_issue;
                    try
                        {
                        preferences_path_ = editor_preferences_path();
                        preferences_      = load_or_migrate_editor_preferences();
                        }
                    catch (std::exception const & error)
                        {
                        core::log_format(core::LogLevel::Warning, "editor", "Could not read editor preferences: {}", error . what());
                        preference_issue = L"Using default editor settings. " + wide(error . what());
                        }
                    workspace_ . restore_layout(preferences_ . workspace);
                    graphics_ . set_vsync(preferences_ . vsync);
                    if (scene . empty() || scene::is_gltf(scene))
                        {
                        auto database = std::make_shared <assets::AssetDatabase const>();
                        establish(tajs::scene::create_default_level(), L"Untitled", {}, {}, database);
                        saved_database_ = std::move(database);
                        }
                    if (!scene . empty())
                        {
                        open(scene);
                        }
                    if (!preference_issue . empty())
                        {
                        workspace_ . set_status(std::move(preference_issue));
                        }
                    }

                void run(std::filesystem::path const & script_path)
                    {
                    std::optional <UiScript> script;
                    if (!script_path . empty())
                        {
                        script . emplace(script_path);
                        compositor_ . enable_profiling();
                        }
                    UiScriptState script_state;
                    window_ . show(!script);
                    using Clock = platform::MessageTimer::Clock;
                    platform::MessageTimer frame_timer;
                    auto                   previous_tick = Clock::now();
                    Clock::time_point      last_frame{};
                    Clock::time_point      next_frame{};
                    Clock::time_point      next_load_update{};
                    HANDLE                 ready_frame_event       = nullptr;
                    unsigned               frame_limit             = 0U;
                    double                 displayed_frame_seconds = 0.0;
                    while (!closed_ && window_ . poll())
                        {
                        auto const tick = Clock::now();
                        workspace_ . poll();
                        present_dirty_ = thumbnails_ . poll() || present_dirty_;
                        if (tick >= next_load_update)
                            {
                            workspace_ . set_system_load(utilization_ . latest());
                            next_load_update = tick + std::chrono::seconds(1);
                            }
                        float const elapsed = std::min(0.05F, std::chrono::duration <float>(tick - previous_tick) . count());
                        previous_tick       = tick;
                        for (auto callbacks = std::exchange(ui_callbacks_, {}); auto & callback : callbacks)
                            {
                            try
                                {
                                callback();
                                }
                            catch (std::exception const & error)
                                {
                                core::log_format(core::LogLevel::Warning, "editor", "Editor dialog action failed: {}", error . what());
                                workspace_ . set_status(wide(error . what()));
                                }
                            }
                        auto const take_events = [&]
                            {
                            auto events  = std::exchange(window_events_, {});
                            auto widgets = workspace_ . take_events();
                            std::ranges::move(widgets, std::back_inserter(events));
                            return events;
                            };
                        for (auto events = take_events(); !events . empty() && !closed_; events = take_events())
                            {
                            for (auto const & event : events)
                                {
                                try
                                    {
                                    dispatch(event);
                                    if (closed_)
                                        {
                                        break;
                                        }
                                    }
                                catch (std::exception const & error)
                                    {
                                    core::log_format(
                                                     core::LogLevel::Warning,
                                                     "editor",
                                                     "Editor action {} failed: {}",
                                                     static_cast <unsigned>(event . action),
                                                     error . what()
                                                    );
                                    workspace_ . set_status(wide(error . what()));
                                    }
                                }
                            }
                        if (!closed_)
                            {
                            for (auto const & event : workspace_ . take_asset_events())
                                {
                                try
                                    {
                                    dispatch_native_asset(event);
                                    }
                                catch (std::exception const & error)
                                    {
                                    core::log_format(core::LogLevel::Warning, "assets", "Asset operation failed: {}", error . what());
                                    set_asset_catalog();
                                    workspace_ . set_status(wide(error . what()));
                                    }
                                }
                            }
                        if (closed_)
                            {
                            break;
                            }
                        if (script && script -> done())
                            {
                            break;
                            }
                        finish_native_import();
                        handle_keys();
                        auto const  client = window_ . client_size();
                        float const dpi    = window_ . dpi_scale();
                        workspace_ . resize(static_cast <float>(client . cx) / dpi, static_cast <float>(client . cy) / dpi);
                        auto const viewport_bounds = workspace_ . viewport_rect();
                        window_ . set_scene_region(
                                                   {
                                                   .left = std::lround(viewport_bounds . x * dpi),
                                                   .top = std::lround(viewport_bounds . y * dpi),
                                                   .right = std::lround(viewport_bounds . right() * dpi),
                                                   .bottom = std::lround(viewport_bounds . bottom() * dpi)
                                                   }
                                                  );
                        SIZE const size = window_ . viewport_size();
                        for (auto const & event : window_ . take_pointer_events())
                            {
                            handle_pointer(event, size);
                            }
                        bool const moving_camera = update_camera(elapsed);
                        bool const window_dirty  = window_ . take_redraw();
                        present_dirty_           = workspace_ . consume_present_dirty() || window_dirty || present_dirty_;
                        if (present_dirty_ && automation_ . requested())
                            {
                            automation_ . publish(workspace_ . semantic_tree());
                            }
                        auto script_delay = std::chrono::milliseconds(0);
                        if (script)
                            {
                            script_state . path_samples = renderer_ . path_samples();
                            script_state . workspace    = workspace_ . profile();
                            script_state . text         = ui::text_layout_stats();
                            script_state . composition  = compositor_ . stats();
                            if (script -> step(workspace_ . semantic_tree(), script_state, tick))
                                {
                                // Apply widget actions through the normal editor event loop before
                                // the script observes the resulting semantic tree.
                                continue;
                                }
                            script_delay = script -> delay_remaining(tick);
                            if (script_delay . count() == 0 && script -> waiting_for_frame(script_state . presented))
                                {
                                present_dirty_ = true;
                                }
                            }
                        if (moving_camera || size . cx != scene_extent_ . cx || size . cy != scene_extent_ . cy)
                            {
                            scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                            }
                        bool const scene_visible     = size . cx > 0 && size . cy > 0;
                        bool const reference_pending = frame_ . output == Output::PathReference &&
                                                       renderer_ . path_samples() < frame_ . reference_samples &&
                                                       renderer_ . frame_plan() . available();
                        bool const temporal_pending = frame_ . output == Output::Lighting && frame_ . temporal_antialiasing &&
                                                      renderer_ . temporal_pending();
                        bool const preview_ready    = renderer_ . preview_texture() . resource != nullptr;
                        bool const has_scene_change = scene_dirty_ != ui::Dirty::None;
                        bool const live_scene       = frame_ . output != Output::PathReference && preferences_ . realtime_viewport;
                        bool const can_record_scene = graphics_ . submission_complete(scene_submission_);
                        bool       render_scene     = scene_visible && can_record_scene && (!preview_ready ||
                                                                                            (has_scene_change && (
                                                                                                moving_camera || scene_waits_for_ui_)) ||
                                                                                            (!present_dirty_ && (
                                                                                                has_scene_change || reference_pending ||
                                                                                                temporal_pending || live_scene)));
                        bool const refresh_overlay = overlay_dirty_ && preview_ready && !has_scene_change;
                        if (client . cx <= 0 || client . cy <= 0 || (!present_dirty_ && !render_scene && !refresh_overlay))
                            {
                            bool const waiting_for_scene = scene_visible && !can_record_scene &&
                                                           (has_scene_change || reference_pending || temporal_pending || live_scene);
                            if (!waiting_for_scene)
                                {
                                last_frame              = {};
                                next_frame              = {};
                                displayed_frame_seconds = 0.0;
                                }
                            DWORD delay = waiting_for_scene ? 4 : (import_pending() || thumbnails_ . pending()) ? 32 : 1000;
                            if (script_delay . count() > 0)
                                {
                                delay = std::min(delay, static_cast <DWORD>(script_delay . count()));
                                }
                            platform::Window::wait_for_events(delay);
                            continue;
                            }
                        if (!graphics_ . try_resize_swap_chain(static_cast <unsigned>(client . cx), static_cast <unsigned>(client . cy)))
                            {
                            platform::Window::wait_for_events(8UL);
                            continue;
                            }
                        if (frame_limit != preferences_ . frame_limit)
                            {
                            frame_limit = preferences_ . frame_limit;
                            next_frame  = {};
                            }
                        auto const frame_start = Clock::now();
                        if (render_scene && preview_ready && frame_start < next_frame)
                            {
                            if (present_dirty_ || refresh_overlay)
                                {
                                // A viewport limit schedules scene work. The workspace keeps
                                // composing in response to input while the scene is paced.
                                render_scene = false;
                                }
                            else
                                {
                                auto deadline = moving_camera || import_pending() || thumbnails_ . pending() ?
                                                    std::min(next_frame, frame_start + std::chrono::milliseconds(16)) :
                                                    next_frame;
                                if (script_delay . count() > 0)
                                    {
                                    deadline = std::min(deadline, tick + script_delay);
                                    }
                                frame_timer . wait_until(deadline);
                                continue;
                                }
                            }
                        if (auto const event = graphics_ . frame_ready_event(); event && event != ready_frame_event)
                            {
                            auto const result = platform::wait_for_messages_or_event(
                                                                                     event,
                                                                                     moving_camera || import_pending() || thumbnails_ .
                                                                                     pending() ?
                                                                                         16U :
                                                                                         INFINITE
                                                                                    );
                            if (result != WAIT_FAILED)
                                {
                                if (result == WAIT_OBJECT_0)
                                    {
                                    ready_frame_event = event;
                                    }
                                // Poll and apply input again after the presentation queue makes room.
                                continue;
                                }
                            }
                        if (render_scene)
                            {
                            renderer_ . resize(static_cast <unsigned>(size . cx), static_cast <unsigned>(size . cy));
                            }
                        auto * commands = graphics_ . try_begin_frame();
                        if (!commands)
                            {
                            platform::Window::wait_for_events(4UL);
                            continue;
                            }
                        if (render_scene && frame_limit != 0U)
                            {
                            auto const period = std::chrono::ceil <Clock::duration>(
                                    std::chrono::duration <double>(1.0 / static_cast <double>(frame_limit))
                                    );
                            // Keep the cadence through small wake-up delays, but never catch up missed frames.
                            next_frame        = next_frame != Clock::time_point{} && frame_start - next_frame < period ?
                                                    next_frame + period :
                                                    frame_start + period;
                            }
                        if (render_scene && last_frame != Clock::time_point{})
                            {
                            if (auto const since_last = std::chrono::duration <double>(frame_start - last_frame) . count(); since_last > 0.0)
                                {
                                displayed_frame_seconds = displayed_frame_seconds > 0.0 ?
                                                              std::lerp(displayed_frame_seconds, since_last, 0.15) :
                                                              since_last;
                                }
                            }
                        if (render_scene)
                            {
                            last_frame = frame_start;
                            }
                        if (render_scene || refresh_overlay)
                            {
                            XMFLOAT2 const viewport{static_cast <float>(size . cx), static_cast <float>(size . cy)};
                            overlay_ . clear();
                            if (frame_ . output != Output::ShadowMap)
                                {
                                draw_view_orientation(camera_, viewport, overlay_);
                                }
                            if (auto const gizmo = viewport_gizmo(viewport))
                                {
                                draw_transform_gizmo(
                                                     *gizmo,
                                                     viewport,
                                                     transform_tool_,
                                                     move_ ? move_ -> active_axis() : std::nullopt,
                                                     overlay_
                                                    );
                                }
                            auto const * selection = selection_bounds_ ? &*selection_bounds_ : nullptr;
                            if (render_scene)
                                {
                                renderer_ . record(camera_, frame_, selection, overlay_);
                                scene_extent_             = size;
                                scene_dirty_              = ui::Dirty::None;
                                float const displayed_fps = preferences_ . realtime_viewport && displayed_frame_seconds > 0.0 ?
                                                                static_cast <float>(1.0 / displayed_frame_seconds) :
                                                                0.0F;
                                workspace_ . set_timings(
                                                         renderer_ . timings(),
                                                         renderer_ . frame_plan(),
                                                         renderer_ . path_samples(),
                                                         displayed_fps
                                                        );
                                }
                            else
                                {
                                renderer_ . record_preview_overlay(selection, overlay_);
                                }
                            overlay_dirty_ = false;
                            }
                        auto const                     preview = renderer_ . preview_texture();
                        std::vector <ui::ImageBinding> images{{
                                .id = Workspace::viewport_texture,
                                .resource = preview . resource,
                                .format = PreviewTexture::format
                                }};
                        auto const &                   draw = workspace_ . draw_list();
                        thumbnails_ . append(graphics_, *commands, draw, *current_ . database, workspace_, images);
                        auto const destination = graphics_ . begin_back_buffer();
                        compositor_ . record(
                                             *commands,
                                             destination,
                                             static_cast <unsigned>(client . cx),
                                             static_cast <unsigned>(client . cy),
                                             dpi,
                                             draw,
                                             images
                                            );
                        graphics_ . end_back_buffer();
                        graphics_ . submit(true, false);
                        if (render_scene)
                            {
                            scene_submission_ = graphics_ . last_submission();
                            }
                        scene_waits_for_ui_ = !render_scene && has_scene_change;
                        ++script_state . presented;
                        if (render_scene)
                            {
                            ++script_state . scene_frames;
                            }
                        ready_frame_event = nullptr;
                        workspace_ . consume_present_dirty();
                        present_dirty_ = false;
                        }
                    graphics_ . wait_idle();
                    }

            private:
                struct ParkedLevelFile
                    {
                    std::wstring                               name;
                    std::filesystem::path                      path;
                    std::optional <scene::NativeLevelSnapshot> saved{};
                    std::uint64_t                              saved_revision = 0ULL;
                    };

                ui::Point dip_point(POINT point) const
                    {
                    auto const dpi = window_ . dpi_scale();
                    return {.x = static_cast <float>(point . x) / dpi, .y = static_cast <float>(point . y) / dpi};
                    }

                static std::shared_ptr <assets::AssetDatabase const> load_asset_catalog(assets::NativeAssetStore const & store)
                    {
                    return std::make_shared <assets::AssetDatabase const>(store . load_catalog());
                    }

                void set_asset_catalog(assets::AssetId selected = {}, bool const reset_selection = false)
                    {
                    workspace_ . set_native_assets(*current_ . database, selected, reset_selection);
                    refresh_asset_references(workspace_ . reference_target());
                    }

                void refresh_asset_references(assets::AssetId asset, bool const report = false)
                    {
                    if (!asset)
                        {
                        return;
                        }
                    try
                        {
                        auto const drafts = inactive_level_drafts();
                        workspace_ . set_project_references(
                                                            asset,
                                                            scene::find_project_references(
                                                                                           native_project_ . get(),
                                                                                           asset,
                                                                                           current_ . database . get(),
                                                                                           &current_ . document,
                                                                                           path_,
                                                                                           drafts
                                                                                          )
                                                           );
                        }
                    catch (...)
                        {
                        workspace_ . set_project_references(asset, std::nullopt);
                        if (report)
                            {
                            throw;
                            }
                        }
                    }

                scene::LevelDraft const & parked_level(assets::AssetId id) const
                    {
                    auto const * draft = history_ . parked_level(id);
                    if (draft == nullptr)
                        {
                        throw std::logic_error("Missing in-memory draft for parked level.");
                        }
                    return *draft;
                    }

                std::vector <scene::ProjectLevelDraft> inactive_level_drafts() const
                    {
                    std::vector <scene::ProjectLevelDraft> drafts;
                    for (auto const & [id, file] : parked_files_)
                        {
                        drafts . push_back(
                                           {
                                           .id = file . saved ? file . saved -> level . id : id,
                                           .name = utf8(file . name),
                                           .path = file . path,
                                           .document = &parked_level(id) . document
                                           }
                                          );
                        }
                    return drafts;
                    }

                void list_native_levels()
                    {
                    native_levels_          = native_project_ -> levels();
                    auto const append_draft = [&](assets::AssetId key, std::filesystem::path const & path, std::wstring_view const name)
                        {
                        if (!path . empty() && !std::ranges::contains(native_levels_, path, &scene::NativeLevelEntry::path))
                            {
                            native_levels_ . push_back({.metadata = {.id = key, .name = utf8(name), .revision = 0ULL}, .path = path});
                            }
                        };
                    if (!native_level_)
                        {
                        append_draft(current_ . level, path_, name_);
                        }
                    for (auto const & [key, file] : parked_files_)
                        {
                        if (!file . saved)
                            {
                            append_draft(key, file . path, file . name);
                            }
                        }
                    std::ranges::sort(native_levels_, {}, &scene::NativeLevelEntry::path);
                    project_ . scenes . clear();
                    for (auto const & level : native_levels_)
                        {
                        project_ . scenes . push_back(level . path);
                        }
                    workspace_ . set_project_levels(native_levels_);
                    }

                void open_native(std::filesystem::path const & path)
                    {
                    bool const project_file = scene::is_native_project(path);
                    auto const descriptor   = project_file ? std::optional(path) : scene::find_native_project(path);
                    if (!descriptor)
                        {
                        throw std::runtime_error("The level must be inside its native project's Levels directory.");
                        }
                    bool const changed_project = !native_project_ || native_project_ -> path() != *descriptor || project_file;
                    auto       next_project    = changed_project ? std::make_unique <scene::NativeProject>(*descriptor) : nullptr;
                    auto &     project         = next_project ? *next_project : *native_project_;
                    auto const startup         = project . startup_level();
                    auto const destination     = project_file ? startup : path;
                    if (!changed_project)
                        {
                        if (destination != path_)
                            {
                            auto const cached = std::ranges::find_if(
                                                                     parked_files_,
                                                                     [&](auto const & item) { return item . second . path == destination; }
                                                                    );
                            if (cached != parked_files_ . end())
                                {
                                visit_level(cached -> first, {});
                                }
                            else
                                {
                                auto       level      = project . read_level(destination);
                                auto const level_name = level . level . name . empty() ?
                                                            level . path . stem() . wstring() :
                                                            wide(level . level . name);
                                auto document = level . level . document;
                                visit_level(
                                            assets::new_asset_id(),
                                            std::move(document),
                                            ParkedLevelFile{.name = level_name, .path = destination, .saved = std::move(level)}
                                           );
                                }
                            }
                        workspace_ . set_status(L"Opened level " + name_);
                        return;
                        }
                    auto level    = project . read_level(destination);
                    auto database = load_asset_catalog(project . asset_store());
                    auto settings = std::make_shared <scene::ProjectRenderSettings const>(project . descriptor() . render_settings);
                    scene::inherit_level_render_settings(level . level . document, *settings);
                    auto const name = level . level . name . empty() ? level . path . stem() . wstring() : wide(level . level . name);
                    establish(level . level . document, name, level . path, level . path, database, settings);
                    native_project_         = std::move(next_project);
                    project_                = {};
                    project_ . name         = native_project_ -> descriptor() . name;
                    project_path_           = native_project_ -> path();
                    saved_database_         = std::move(database);
                    saved_project_settings_ = std::move(settings);
                    native_revisions_       = scene::project_asset_revisions(*native_project_);
                    thumbnails_ . clear();
                    native_level_            = std::move(level);
                    project_ . startup_scene = startup;
                    list_native_levels();
                    set_asset_catalog({}, true);
                    workspace_ . set_status(
                                            (project_file ? L"Opened project " : L"Opened level ") +
                                            (project_file ? project_name() : name_)
                                           );
                    sync_view();
                    }

                void open(std::filesystem::path const & source)
                    {
                    auto const path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
                    if (scene::is_native_project(path) || scene::is_native_level(path))
                        {
                        open_native(path);
                        }
                    else if (scene::is_gltf(path))
                        {
                        begin_native_import(path, assets::AssetKind::StaticMesh);
                        }
                    else
                        {
                        throw std::invalid_argument("Open a .tproject or .tlevel file, or import a glTF or GLB.");
                        }
                    }

                void establish(
                        LevelDocument                                        document,
                        std::wstring                                         name,
                        std::filesystem::path                                destination,
                        std::filesystem::path                                source,
                        std::shared_ptr <assets::AssetDatabase const>        database = {},
                        std::shared_ptr <scene::ProjectRenderSettings const> settings = {}
                        )
                    {
                    if (!database)
                        {
                        database = current_ . database;
                        }
                    auto const frame = effective_frame(document);
                    viewport_world_  = scene::evaluate_world(document, *database);
                    renderer_ . set_world(viewport_world_, renderer::frame_needs_ray_scene(frame));
                    renderer_ . reset_surface_history();
                    scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
                    hidden_objects_ . clear();
                    viewport_scene_ = {};
                    frame_          = frame;
                    history_ . reset(
                                     current_,
                                     {
                                     .document         = std::move(document),
                                     .database         = std::move(database),
                                     .project_settings = std::move(settings)
                                     }
                                    );
                    parked_files_ . clear();
                    move_ . reset();
                    saved_revision_ = current_ . revision;
                    ++scene_session_;
                    name_         = std::move(name);
                    path_         = std::move(destination);
                    active_scene_ = std::move(source);
                    native_level_ . reset();
                    camera_ = bookmark_ = scene::evaluate_scene_camera(current_ . document);
                    workspace_ . set_status({});
                    sync_document();
                    workspace_ . set_native_assets(*current_ . database);
                    workspace_ . set_scene_session(scene_session_);
                    }

                void publish_new_level_view(Edit const & staged)
                    {
                    auto const frame = effective_frame(staged . document);
                    auto       world = scene::evaluate_world(staged . document, *staged . database);
                    renderer_ . set_world(world, renderer::frame_needs_ray_scene(frame));
                    viewport_world_ = std::move(world);
                    hidden_objects_ . clear();
                    viewport_scene_ = {};
                    renderer_ . reset_surface_history();
                    frame_       = frame;
                    scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
                    }

                void activate_level_file(ParkedLevelFile file)
                    {
                    path_           = active_scene_ = std::move(file . path);
                    name_           = std::move(file . name);
                    saved_revision_ = file . saved_revision;
                    native_level_   = std::move(file . saved);
                    camera_         = bookmark_ = scene::evaluate_scene_camera(current_ . document);
                    workspace_ . set_scene_session(++scene_session_);
                    }

                void visit_level(
                        assets::AssetId                 key,
                        LevelDocument                   document,
                        std::optional <ParkedLevelFile> new_file = std::nullopt
                        )
                    {
                    auto const previous = current_ . level;
                    history_ . visit(
                                     current_,
                                     {.document = std::move(document), .level = key},
                                     [&](Edit const & staged) { publish_new_level_view(staged); }
                                    );
                    parked_files_ . insert_or_assign(
                                                     previous,
                                                     ParkedLevelFile{
                                                     .name = std::move(name_),
                                                     .path = std::move(path_),
                                                     .saved = std::move(native_level_),
                                                     .saved_revision = saved_revision_
                                                     }
                                                    );
                    if (new_file)
                        {
                        new_file -> saved_revision = current_ . revision;
                        }
                    else
                        {
                        new_file = std::move(parked_files_ . extract(key) . mapped());
                        }
                    activate_level_file(std::move(*new_file));
                    list_native_levels();
                    sync_document();
                    }

                bool dirty() const
                    {
                    return current_ . revision != saved_revision_ || (move_ && move_ -> changed);
                    }

                bool assets_dirty() const { return current_ . database != saved_database_; }

                scene::ProjectRenderSettings const & project_render_settings() const
                    {
                    static scene::ProjectRenderSettings const defaults;
                    return current_ . project_settings ? *current_ . project_settings : defaults;
                    }

                bool project_settings_dirty() const
                    {
                    return saved_project_settings_ && project_render_settings() != *saved_project_settings_;
                    }

                struct PendingSettingsWrite
                    {
                    scene::ProjectRenderSettings settings;
                    assets::NativeDocumentWrite  document;
                    };

                std::optional <PendingSettingsWrite> prepare_settings_write() const
                    {
                    if (!project_settings_dirty())
                        {
                        return std::nullopt;
                        }
                    auto const & settings = project_render_settings();
                    return PendingSettingsWrite{.settings = settings, .document = native_project_ -> settings_write(settings)};
                    }

                void accept_settings_write(std::optional <PendingSettingsWrite> write)
                    {
                    if (!write)
                        {
                        return;
                        }
                    native_project_ -> accept_settings_write(std::move(write -> settings), std::move(write -> document . contents));
                    saved_project_settings_ = current_ . project_settings;
                    }

                bool save_native_level(bool const use_picker)
                    {
                    if (!native_project_)
                        {
                        return save_project();
                        }
                    auto destination = path_;
                    if (use_picker || !native_level_ || destination . empty())
                        {
                        auto const suggestion = native_project_ -> levels_directory() / (name_ + L".tlevel");
                        destination           = window_ . select_scene_destination(suggestion . wstring());
                        }
                    if (destination . empty())
                        {
                        return false;
                        }
                    auto       settings  = prepare_settings_write();
                    auto const documents = settings ?
                                               std::span <assets::NativeDocumentWrite const>(&settings -> document, 1ULL) :
                                               std::span <assets::NativeDocumentWrite const>{};
                    native_level_ = scene::save_project_level(
                                                              *native_project_,
                                                              destination,
                                                              current_ . document,
                                                              native_level_ ? &*native_level_ : nullptr,
                                                              *saved_database_,
                                                              *current_ . database,
                                                              native_revisions_,
                                                              documents
                                                             );
                    accept_settings_write(std::move(settings));
                    saved_database_ = current_ . database;
                    active_scene_   = path_ = native_level_ -> path;
                    name_           = wide(native_level_ -> level . name);
                    saved_revision_ = current_ . revision;
                    list_native_levels();
                    set_asset_catalog();
                    workspace_ . set_status(L"Saved " + path_ . filename() . wstring());
                    sync_view();
                    return true;
                    }

                bool save_project()
                    {
                    if (native_project_)
                        {
                        auto                                      settings = prepare_settings_write();
                        std::vector <assets::NativeDocumentWrite> documents;
                        if (settings)
                            {
                            documents . push_back(settings -> document);
                            }
                        std::optional <scene::PreparedLevelSave>                            active;
                        std::vector <std::pair <assets::AssetId, scene::PreparedLevelSave>> parked;
                        if (dirty())
                            {
                            active = scene::prepare_level_save(
                                                               *native_project_,
                                                               path_,
                                                               current_ . document,
                                                               native_level_ ? &*native_level_ : nullptr
                                                              );
                            documents . push_back(active -> write);
                            }
                        for (auto const & [id, file] : parked_files_)
                            {
                            auto const & draft = parked_level(id);
                            if (draft . revision == file . saved_revision)
                                {
                                continue;
                                }
                            auto prepared = scene::prepare_level_save(
                                                                      *native_project_,
                                                                      file . path,
                                                                      draft . document,
                                                                      file . saved ? &*file . saved : nullptr
                                                                     );
                            documents . push_back(prepared . write);
                            parked . emplace_back(id, std::move(prepared));
                            }
                        scene::write_project_changes(
                                                     *native_project_,
                                                     *saved_database_,
                                                     *current_ . database,
                                                     native_revisions_,
                                                     documents
                                                    );
                        accept_settings_write(std::move(settings));
                        saved_database_ = current_ . database;
                        if (active)
                            {
                            native_level_   = active -> take_snapshot();
                            saved_revision_ = current_ . revision;
                            }
                        for (auto & [id, prepared] : parked)
                            {
                            auto & file           = parked_files_ . at(id);
                            file . saved          = prepared . take_snapshot();
                            file . saved_revision = parked_level(id) . revision;
                            }
                        list_native_levels();
                        set_asset_catalog();
                        workspace_ . set_status(L"Saved project");
                        sync_view();
                        return true;
                        }
                    auto const destination = window_ . select_project_destination(L"Project.tproject");
                    if (destination . empty())
                        {
                        return false;
                        }

                    scene::create_native_project(
                                                 destination,
                                                 utf8(destination . stem() . wstring()),
                                                 {.name = "Main", .document = current_ . document},
                                                 *current_ . database
                                                );
                    native_project_         = std::make_unique <scene::NativeProject>(destination);
                    saved_project_settings_ = current_ . project_settings = std::make_shared <scene::ProjectRenderSettings const>(
                                                   native_project_ -> descriptor() . render_settings
                                                  );
                    project_path_            = native_project_ -> path();
                    native_level_            = native_project_ -> read_level(native_project_ -> startup_level());
                    project_ . name          = native_project_ -> descriptor() . name;
                    name_                    = wide(native_level_ -> level . name);
                    project_ . startup_scene = active_scene_ = path_ = native_level_ -> path;
                    saved_database_          = current_ . database;
                    saved_revision_          = current_ . revision;
                    native_revisions_        = scene::project_asset_revisions(*native_project_);
                    list_native_levels();
                    set_asset_catalog();
                    workspace_ . set_status(L"Saved " + destination . filename() . wstring());
                    sync_view();
                    return true;
                    }

                using Continuation = std::function <void()>;

                void confirm_leave(std::wstring message, std::function <bool()> save_action, Continuation proceed)
                    {
                    transition_prompt_ = true;
                    workspace_ . show_prompt(
                                             L"Unsaved changes",
                                             std::move(message),
                                             [this, save_action = std::move(save_action), proceed = std::move(proceed)](
                                                     unsigned answer
                                                     ) mutable
                                                 {
                                                 ui_callbacks_ . emplace_back(
                                                                              [this, answer, save_action = std::move(save_action),
                                                                                  proceed = std::move(proceed)]() mutable
                                                                                  {
                                                                                  transition_prompt_ = false;
                                                                                  if (answer == 1U || (answer == 0U && save_action()))
                                                                                      {
                                                                                      proceed();
                                                                                      }
                                                                                  }
                                                                             );
                                                 }
                                            );
                    }

                void finish_before_leaving(Continuation proceed)
                    {
                    finish_move(false);
                    if (!dirty())
                        {
                        proceed();
                        return;
                        }
                    confirm_leave(
                                  L"Save changes to \u201C" + name_ + L"\u201D before leaving?",
                                  [this] { return save(false); },
                                  std::move(proceed)
                                 );
                    }

                bool save(bool const use_picker)
                    {
                    finish_move(false);
                    return save_native_level(use_picker);
                    }

                void finish_before_project_change(Continuation proceed)
                    {
                    finish_move(false);
                    bool const has_parked_changes = std::ranges::any_of(
                                                                        parked_files_,
                                                                        [&](auto const & entry)
                                                                            {
                                                                            return parked_level(entry . first) . revision !=
                                                                                   entry . second . saved_revision;
                                                                            }
                                                                       );
                    if (dirty() || assets_dirty() || project_settings_dirty() || has_parked_changes)
                        {
                        confirm_leave(
                                      L"Save project and Level drafts before leaving?",
                                      [this] { return save_project(); },
                                      std::move(proceed)
                                     );
                        }
                    else
                        {
                        proceed();
                        }
                    }

                bool import_pending() const { return pending_native_import_ . has_value(); }

                void begin_native_import(
                        std::filesystem::path const & source,
                        assets::AssetKind             kind,
                        assets::AssetId               existing           = {},
                        bool const                    use_as_environment = false,
                        bool const                    managed_source     = false,
                        bool const                    relink             = false
                        )
                    {
                    if (source . empty() || import_pending())
                        {
                        return;
                        }
                    auto const   path    = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
                    auto const * record  = current_ . database -> find(existing);
                    bool const   managed = managed_source || (record && record -> import_provenance &&
                                                              record -> import_provenance -> mode == assets::ImportSourceMode::Managed);
                    auto task = std::async(
                                           std::launch::async,
                                           [path, kind, managed]
                                               {
                                               return assets::read_native_import(path, kind, managed);
                                               }
                                          );
                    pending_native_import_ = PendingNativeImport{
                            .source = path,
                            .options = {
                            .project_root = native_project_ ? native_project_ -> path() . parent_path() : std::filesystem::path{},
                            .existing     = existing,
                            .mode         = managed_source ? std::optional(assets::ImportSourceMode::Managed) : std::nullopt,
                            .refresh      = static_cast <bool>(existing),
                            .relink       = relink,
                            },
                            .scene_session = scene_session_,
                            .use_as_environment = use_as_environment,
                            .result = std::move(task)
                            };
                    workspace_ . set_assets_busy(true);
                    workspace_ . set_status((existing ? L"Reimporting " : L"Importing ") + path . filename() . wstring());
                    }

                void publish_native_import(
                        assets::AssetDatabase         edited,
                        assets::NativeImportResult    result,
                        std::filesystem::path const & source,
                        bool                          refresh,
                        bool                          use_as_environment
                        )
                    {
                    std::optional <LevelDocument> document;
                    if (use_as_environment)
                        {
                        document         = current_ . document;
                        auto environment = scene::authored_environment(*document) ?
                                               *scene::authored_environment(*document) :
                                               scene::Environment{};
                        environment . texture = result . asset;
                        scene::set_level_environment(*document, edited, environment);
                        }
                    change_native_assets(std::move(edited), result . asset, refresh || use_as_environment, std::move(document));
                    for (auto const & note : result . diagnostics)
                        {
                        core::log(core::LogLevel::Warning, "assets", note);
                        }
                    workspace_ . set_status(
                                            result . diagnostics . empty() ?
                                                (refresh ? L"Reimported " : L"Imported ") + source . filename() . wstring() :
                                                wide(result . diagnostics . front())
                                           );
                    }

                void finish_native_import()
                    {
                    if (!pending_native_import_ || pending_native_import_ -> result . wait_for(std::chrono::seconds(0)) !=
                        std::future_status::ready)
                        {
                        return;
                        }
                    auto pending = std::move(*pending_native_import_);
                    pending_native_import_ . reset();
                    workspace_ . set_assets_busy(false);
                    if (pending . scene_session != scene_session_)
                        {
                        return;
                        }
                    try
                        {
                        auto edited = *current_ . database;
                        auto result = assets::apply_native_import(edited, pending . result . get(), pending . options);
                        if (pending . options . existing)
                            {
                            result . asset = pending . options . existing;
                            }
                        if (result . replace_hierarchy)
                            {
                            transition_prompt_ = true;
                            workspace_ . show_prompt(
                                                     L"Reimport Blueprint",
                                                     L"The existing Blueprint hierarchy may contain edits. Preserve it or replace it with the imported hierarchy.",
                                                     [this, edited = std::move(edited), result = std::move(result), source = std::move(
                                                              pending . source
                                                             ),
                                                         use_as_environment = pending . use_as_environment](unsigned answer) mutable
                                                         {
                                                         ui_callbacks_ . emplace_back(
                                                                                      [this, edited = std::move(edited), result = std::move(
                                                                                               result
                                                                                              ),
                                                                                          source = std::move(source), use_as_environment,
                                                                                          answer]() mutable
                                                                                          {
                                                                                          transition_prompt_ = false;
                                                                                          if (answer > 1U)
                                                                                              {
                                                                                              return;
                                                                                              }
                                                                                          if (answer == 1U)
                                                                                              {
                                                                                              assets::replace_imported_hierarchy(
                                                                                                   edited,
                                                                                                   std::move(*result . replace_hierarchy)
                                                                                                  );
                                                                                              result . diagnostics . insert(
                                                                                                   result . diagnostics . begin(),
                                                                                                   "Replaced the imported Blueprint hierarchy."
                                                                                                  );
                                                                                              }
                                                                                          else
                                                                                              {
                                                                                              result . diagnostics . insert(
                                                                                                   result . diagnostics . begin(),
                                                                                                   "Preserved the existing Blueprint hierarchy."
                                                                                                  );
                                                                                              }
                                                                                          publish_native_import(
                                                                                               std::move(edited),
                                                                                               std::move(result),
                                                                                               source,
                                                                                               true,
                                                                                               use_as_environment
                                                                                              );
                                                                                          }
                                                                                     );
                                                         },
                                                     L"Preserve",
                                                     L"Replace"
                                                    );
                            return;
                            }
                        publish_native_import(
                                              std::move(edited),
                                              std::move(result),
                                              pending . source,
                                              pending . options . refresh,
                                              pending . use_as_environment
                                             );
                        }
                    catch (std::exception const & error)
                        {
                        core::log_format(core::LogLevel::Warning, "assets", "Import failed: {}", error . what());
                        workspace_ . set_status(wide(error . what()));
                        }
                    }

                void change_native_assets(
                        assets::AssetDatabase         database,
                        assets::AssetId               selected,
                        bool                          affects_scene,
                        std::optional <LevelDocument> authored           = std::nullopt,
                        std::optional <Selection>     authored_selection = std::nullopt
                        )
                    {
                    finish_move(false);
                    auto       next      = std::make_shared <assets::AssetDatabase const>(std::move(database));
                    auto       document  = authored ? std::move(*authored) : current_ . document;
                    auto const selection = authored_selection . value_or(current_ . selection);
                    history_ . commit(
                                      current_,
                                      {
                                      .document         = std::move(document),
                                      .selection        = selection,
                                      .database         = std::move(next),
                                      .project_settings = current_ . project_settings
                                      },
                                      authored . has_value(),
                                      [&](Edit const & staged)
                                          {
                                          if (affects_scene)
                                              {
                                              publish_scene(
                                                            staged . document,
                                                            renderer::frame_needs_ray_scene(frame_),
                                                            staged . database . get()
                                                           );
                                              }
                                          }
                                     );
                    thumbnails_ . clear();
                    if (affects_scene)
                        {
                        sync_document();
                        }
                    else
                        {
                        sync_view();
                        }
                    set_asset_catalog(selected);
                    workspace_ . set_status(L"Project assets edited");
                    }

                void place_native(assets::AssetId asset)
                    {
                    auto     document = current_ . document;
                    XMFLOAT3 position{};
                    XMStoreFloat3(&position, XMLoadFloat3(&camera_ . position) + camera_ . forward() * 3.0F);
                    auto const entity = scene::place_asset(document, *current_ . database, asset, position);
                    change(std::move(document), {entity});
                    }

                void dispatch_native_asset(AssetEvent const & event)
                    {
                    using enum AssetAction;
                    if (transition_prompt_ || (event . scene_session && event . scene_session != scene_session_))
                        {
                        return;
                        }
                    if (event . action == SetEntityProperty)
                        {
                        if (event . scene_session != scene_session_)
                            {
                            return;
                            }
                        auto       document = current_ . document;
                        auto const text     = event . value ? std::optional(utf8(*event . value)) : std::nullopt;
                        try
                            {
                            if (scene::apply_property_edit(document, {.entity = event . entity, .property = event . property, .value = text}))
                                {
                                change(std::move(document), current_ . selection);
                                }
                            }
                        catch (...)
                            {
                            sync_inspector();
                            throw;
                            }
                        return;
                        }
                    if (event . action == AddComponent || event . action == RemoveComponent || event . action == MakeActive)
                        {
                        using enum scene::ComponentOperation;
                        auto const operation = event . action == AddComponent ?
                                                   Attach :
                                                   event . action == RemoveComponent ?
                                                       Remove :
                                                       Activate;
                        auto document = current_ . document;
                        scene::edit_entity_component(
                                                     document,
                                                     event . entity,
                                                     operation,
                                                     event . property,
                                                     event . reference,
                                                     event . value ? std::filesystem::path(*event . value) : std::filesystem::path{}
                                                    );
                        change(std::move(document), {event . entity});
                        return;
                        }
                    if (event . action == Import)
                        {
                        if (import_pending())
                            {
                            return;
                            }
                        auto const source = event . value ?
                                                std::filesystem::path(*event . value) :
                                                event . kind == assets::AssetKind::Texture2D ?
                                                    window_ . select_material_texture() :
                                                    event . kind == assets::AssetKind::EnvironmentTexture ?
                                                        window_ . select_environment() :
                                                        window_ . select_mesh_asset();
                        begin_native_import(source, event . kind, {}, false, event . managed_source);
                        return;
                        }
                    if (event . action == Save)
                        {
                        save_project();
                        return;
                        }
                    if (event . action == OpenLevel)
                        {
                        if (!native_project_)
                            {
                            throw std::runtime_error("Open a project first.");
                            }
                        list_native_levels();
                        auto const level = std::ranges::find_if(
                                                                native_levels_,
                                                                [&](auto const & entry) { return entry . metadata . id == event . asset; }
                                                               );
                        if (level == native_levels_ . end())
                            {
                            throw std::runtime_error("Select a project Level.");
                            }
                        open(level -> path);
                        return;
                        }
                    if (event . action == FindReferences)
                        {
                        refresh_asset_references(event . asset, true);
                        return;
                        }
                    if (event . action == Reimport || event . action == Relink)
                        {
                        auto const * record = current_ . database -> find(event . asset);
                        if (!record || record -> source . empty())
                            {
                            throw std::runtime_error("This asset has no external source.");
                            }
                        auto source = record -> source;
                        if (event . action == Relink)
                            {
                            auto const gltf = record -> kind() == assets::AssetKind::StaticMesh || record -> kind() ==
                                              assets::AssetKind::Material ||
                                              record -> kind() == assets::AssetKind::Composition || record -> source_key .
                                              starts_with("texture:");
                            source = event . value ?
                                         std::filesystem::path(*event . value) :
                                         gltf ?
                                             window_ . select_mesh_asset() :
                                             record -> kind() == assets::AssetKind::Texture2D ?
                                                 window_ . select_material_texture() :
                                                 window_ . select_environment();
                            }
                        begin_native_import(source, record -> kind(), record -> id, false, false, event . action == Relink);
                        return;
                        }
                    if (event . action == Place)
                        {
                        place_native(event . asset);
                        return;
                        }
                    if (event . action == SetEnvironment)
                        {
                        auto environment = scene::authored_environment(current_ . document) ?
                                               *scene::authored_environment(current_ . document) :
                                               scene::Environment{};
                        environment . texture = event . asset;
                        change_environment(environment);
                        return;
                        }
                    if (event . action == Delete && native_project_)
                        {
                        auto const drafts = inactive_level_drafts();
                        for (auto const & reference : scene::find_project_references(
                                                                                     native_project_ . get(),
                                                                                     event . asset,
                                                                                     current_ . database . get(),
                                                                                     &current_ . document,
                                                                                     path_,
                                                                                     drafts
                                                                                    ))
                            {
                            if (reference . kind == scene::ProjectReferenceKind::Level && !reference . entity)
                                {
                                throw std::invalid_argument("A Level refers to this asset: " + reference . name);
                                }
                            }
                        }
                    auto const operation = [&]
                        {
                        switch (event . action)
                            {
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
                            case SetTextureMipmaps:
                                return scene::AssetOperation::SetTextureMipmaps;
                            case AssignMaterial:
                                return scene::AssetOperation::AssignMaterial;
                            case CreateSlotInstance:
                                return scene::AssetOperation::CreateSlotInstance;
                            case SetMeshCollision:
                                return scene::AssetOperation::SetMeshCollision;
                            case SetMeshBuildSetting:
                                return scene::AssetOperation::SetMeshBuildSetting;
                            case UpdateComposition:
                                return scene::AssetOperation::UpdateComposition;
                            default:
                                throw std::logic_error("Unexpected asset authoring operation.");
                            }
                        }();
                    auto       database = *current_ . database;
                    auto       document = current_ . document;
                    auto const result   = scene::apply_asset_edit(
                                                                  document,
                                                                  database,
                                                                  {
                                                                  .operation = operation,
                                                                  .asset = event . asset,
                                                                  .reference = event . reference,
                                                                  .kind = event . kind,
                                                                  .property = event . property,
                                                                  .value = event . value ? std::optional(utf8(*event . value)) : std::nullopt,
                                                                  .slot = event . slot,
                                                                  .entity = event . entity,
                                                                  .texture = event . texture_binding,
                                                                  .role = event . composition_role
                                                                  }
                                                                 );
                    if (!result . changed)
                        {
                        return;
                        }
                    if (event . action == AssignMaterial)
                        {
                        change(std::move(document), current_ . selection);
                        return;
                        }
                    change_native_assets(
                                         std::move(database),
                                         result . selected,
                                         result . affects_world,
                                         result . level_changed ? std::optional(std::move(document)) : std::nullopt
                                        );
                    }

                std::wstring project_name() const
                    {
                    return project_ . name . empty() ? project_path_ . stem() . wstring() : wide(project_ . name);
                    }

                void sync_view()
                    {
                    workspace_ . set_view(
                                          name_,
                                          project_name(),
                                          dirty() || project_settings_dirty(),
                                          transform_tool_,
                                          history_ . can_undo(),
                                          history_ . can_redo(),
                                          frame_,
                                          preferences_,
                                          current_ . document
                                         );
                    project_ . dirty_scenes . clear();
                    for (auto const & [id, file] : parked_files_)
                        {
                        if (parked_level(id) . revision != file . saved_revision)
                            {
                            project_ . dirty_scenes . push_back(file . path);
                            }
                        }
                    std::ranges::sort(project_ . dirty_scenes);
                    workspace_ . set_project_scene_tabs(project_, active_scene_);
                    workspace_ . set_render_settings(current_ . document, project_render_settings(), static_cast <bool>(native_project_));
                    }

                void sync_camera_clip()
                    {
                    auto const authored_camera = scene::evaluate_scene_camera(current_ . document);
                    for (auto * camera : {&camera_, &bookmark_})
                        {
                        camera -> near_distance_m      = authored_camera . near_distance_m;
                        camera -> far_distance_m       = authored_camera . far_distance_m;
                        camera -> vertical_fov_degrees = authored_camera . vertical_fov_degrees;
                        }
                    }

                FrameOptions effective_frame(LevelDocument const & document) const
                    {
                    auto frame                = frame_options(document . render_settings);
                    frame . output            = frame_ . output;
                    frame . ambient_occlusion = frame . ambient_occlusion && !no_ao_override_;
                    return frame;
                    }

                void apply_editor_preferences()
                    {
                    graphics_ . set_vsync(preferences_ . vsync);
                    sync_view();
                    sync_inspector();
                    workspace_ . set_status({});
                    save_preferences();
                    }

                void save_preferences()
                    {
                    try
                        {
                        if (preferences_path_ . empty())
                            {
                            preferences_path_ = editor_preferences_path();
                            }
                        save_editor_preferences(preferences_path_, preferences_);
                        }
                    catch (std::exception const & error)
                        {
                        core::log_format(core::LogLevel::Warning, "editor", "Could not save editor preferences: {}", error . what());
                        workspace_ . set_status(L"Applied for this session. " + wide(error . what()));
                        }
                    }

                void sync_document()
                    {
                    sync_outliner();
                    sync_inspector();
                    sync_view();
                    refresh_asset_references(workspace_ . reference_target());
                    }

                void sync_outliner()
                    {
                    workspace_ . set_scene(current_ . document, viewport_scene_ . hidden);
                    }

                void publish_scene(LevelDocument const & document, bool ray_scene, assets::AssetDatabase const * database = nullptr)
                    {
                    auto staged = viewport_scene(document, hidden_objects_);
                    auto world  = scene::evaluate_world(staged . document(document), database ? *database : *current_ . database);
                    renderer_ . set_world(world, ray_scene);
                    viewport_world_ = std::move(world);
                    viewport_scene_ = std::move(staged);
                    scene_dirty_    = scene_dirty_ | ui::Dirty::Scene;
                    }

                void change_viewport_visibility(std::unordered_set <scene::EntityId> hidden)
                    {
                    auto staged = viewport_scene(current_ . document, hidden);
                    auto world  = scene::evaluate_world(staged . document(current_ . document), *current_ . database);
                    renderer_ . set_world(world, renderer::frame_needs_ray_scene(frame_));
                    hidden_objects_ = std::move(hidden);
                    viewport_world_ = std::move(world);
                    viewport_scene_ = std::move(staged);
                    renderer_ . reset_surface_history();
                    sync_outliner();
                    sync_outline(selection_index());
                    scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                    }

                void toggle_object_visibility(int const index)
                    {
                    if (index < 0 || static_cast <std::size_t>(index) >= current_ . document . objects . size())
                        {
                        return;
                        }
                    auto       hidden = hidden_objects_;
                    auto const id     = current_ . document . objects[index] . id;
                    if (!hidden . erase(id))
                        {
                        if (viewport_scene_ . is_hidden(index))
                            {
                            workspace_ . set_status(L"Show the parent to reveal this entity.");
                            return;
                            }
                        hidden . insert(id);
                        }
                    change_viewport_visibility(std::move(hidden));
                    }

                int selection_index() const
                    {
                    return selection_index(current_ . selection);
                    }

                int selection_index(Selection selection) const
                    {
                    if (selection . id == 0ULL)
                        {
                        return no_selection;
                        }
                    auto const & objects  = current_ . document . objects;
                    auto const   selected = std::ranges::find(objects, selection . id, &SceneObject::id);
                    return selected == objects . end() ? no_selection : static_cast <int>(selected - objects . begin());
                    }

                void sync_inspector()
                    {
                    int const index = selection_index();
                    sync_outline(index);
                    workspace_ . set_inspector(current_ . document, index);
                    }

                void sync_outline(int const index)
                    {
                    selection_bounds_ . reset();
                    selection_world_ . reset();
                    if (index >= 0 && !viewport_scene_ . is_hidden(index))
                        {
                        scene::SceneTransforms const transforms(current_ . document);
                        auto const                   world = transforms . world(index);
                        selection_bounds_ = entity_bounds(viewport_world_, current_ . document . objects[index] . id, world);
                        XMStoreFloat4x4(&selection_world_ . emplace(), world);
                        }
                    }

                std::optional <TransformGizmo> viewport_gizmo(XMFLOAT2 viewport) const
                    {
                    if (transform_tool_ == TransformTool::Select || !selection_world_ || frame_ . output == Output::ShadowMap)
                        {
                        return std::nullopt;
                        }
                    auto const & world = move_ && transform_tool_ != TransformTool::Move ? move_ -> world_start : *selection_world_;
                    return make_transform_gizmo(camera_, XMLoadFloat4x4(&world), viewport, transform_tool_, local_transform_);
                    }

                void frame_selection()
                    {
                    if (!selection_bounds_)
                        {
                        return;
                        }
                    auto const size = window_ . viewport_size();
                    if (size . cx <= 0 || size . cy <= 0)
                        {
                        return;
                        }
                    auto const  min        = XMLoadFloat3(&selection_bounds_ -> min);
                    auto const  max        = XMLoadFloat3(&selection_bounds_ -> max);
                    auto const  center     = (max + min) * 0.5F;
                    float const radius     = std::max(0.15F, XMVectorGetX(XMVector3Length(max - min)) * 0.5F);
                    auto const  projection = camera_ . projection(static_cast <float>(size . cx) / static_cast <float>(size . cy));
                    float const scale      = std::max(XMVectorGetX(projection . r[0]), XMVectorGetY(projection . r[1]));
                    float const distance   = radius * std::sqrt(1.0F + scale * scale) * 1.1F + camera_ . near_distance_m;
                    XMStoreFloat3(&camera_ . position, center - camera_ . forward() * distance);
                    renderer_ . reset_surface_history();
                    scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                    window_ . focus_scene();
                    }

                void select(Selection selection)
                    {
                    current_ . selection = selection;
                    sync_inspector();
                    overlay_dirty_ = true;
                    }

                void change(LevelDocument document, Selection selection, bool const update_geometry = true)
                    {
                    auto const camera_changed = document . active_camera != current_ . document . active_camera;
                    auto const frame          = effective_frame(document);
                    bool const ray_scene      = renderer::frame_needs_ray_scene(frame);
                    history_ . commit(
                                      current_,
                                      {
                                      .document         = std::move(document),
                                      .selection        = selection,
                                      .database         = current_ . database,
                                      .project_settings = current_ . project_settings
                                      },
                                      true,
                                      [&](Edit const & staged)
                                          {
                                          if (update_geometry || (ray_scene && !renderer::frame_needs_ray_scene(frame_)))
                                              {
                                              publish_scene(staged . document, ray_scene, staged . database . get());
                                              }
                                          }
                                     );
                    frame_       = frame;
                    scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
                    if (camera_changed)
                        {
                        camera_ = scene::evaluate_scene_camera(current_ . document);
                        }
                    sync_camera_clip();
                    workspace_ . set_status({});
                    if (update_geometry)
                        {
                        sync_document();
                        }
                    else
                        {
                        sync_view();
                        }
                    }

                void restore(scene::HistoryDirection direction)
                    {
                    finish_move(false);
                    auto const prior_level    = current_ . level;
                    auto const prior_database = current_ . database;
                    auto const prior_camera   = current_ . document . active_camera;
                    auto       frame          = frame_;
                    if (!history_ . restore(
                                            current_,
                                            direction,
                                            [&](Edit const & staged)
                                                {
                                                frame = effective_frame(staged . document);
                                                if (staged . level != prior_level)
                                                    {
                                                    publish_new_level_view(staged);
                                                    }
                                                else
                                                    {
                                                    publish_scene(
                                                                  staged . document,
                                                                  renderer::frame_needs_ray_scene(frame),
                                                                  staged . database . get()
                                                                 );
                                                    }
                                                }
                                           ))
                        {
                        return;
                        }
                    frame_ = frame;
                    if (current_ . level != prior_level)
                        {
                        parked_files_ . insert_or_assign(
                                                         prior_level,
                                                         ParkedLevelFile{
                                                         .name = std::move(name_),
                                                         .path = std::move(path_),
                                                         .saved = std::move(native_level_),
                                                         .saved_revision = saved_revision_
                                                         }
                                                        );
                        activate_level_file(std::move(parked_files_ . extract(current_ . level) . mapped()));
                        list_native_levels();
                        }
                    else if (current_ . document . active_camera != prior_camera)
                        {
                        camera_ = scene::evaluate_scene_camera(current_ . document);
                        }
                    sync_camera_clip();
                    workspace_ . set_status({});
                    sync_document();
                    if (current_ . database != prior_database)
                        {
                        thumbnails_ . clear();
                        set_asset_catalog();
                        }
                    }

                void change_level_setting(std::size_t const index, std::optional <std::wstring_view> value)
                    {
                    auto const & setting  = scene::render_setting_schema() . at(index);
                    auto         document = current_ . document;
                    try
                        {
                        auto const parsed  = value ? std::optional(utf8(*value)) : std::nullopt;
                        bool const changed = scene::edit_level_render_setting(
                                                                              document,
                                                                              project_render_settings(),
                                                                              setting . key,
                                                                              parsed ?
                                                                                  std::optional <std::string_view>(*parsed) :
                                                                                  std::nullopt
                                                                             );
                        if (changed)
                            {
                            change(std::move(document), current_ . selection, false);
                            }
                        }
                    catch (...)
                        {
                        sync_view();
                        throw;
                        }
                    }

                void change_project_settings(scene::ProjectRenderSettings settings)
                    {
                    if (!native_project_ || settings == project_render_settings())
                        {
                        return;
                        }
                    scene::validate_project_render_settings(settings);
                    auto next               = current_;
                    next . project_settings = std::make_shared <scene::ProjectRenderSettings const>(std::move(settings));
                    scene::inherit_level_render_settings(next . document, *next . project_settings);
                    auto const frame = effective_frame(next . document);
                    history_ . commit(
                                      current_,
                                      std::move(next),
                                      false,
                                      [&](Edit const & staged)
                                          {
                                          if (renderer::frame_needs_ray_scene(frame) && !renderer::frame_needs_ray_scene(frame_))
                                              {
                                              publish_scene(staged . document, true, staged . database . get());
                                              }
                                          }
                                     );
                    frame_       = frame;
                    scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                    workspace_ . set_status(L"Project settings edited");
                    sync_view();
                    }

                void change_camera_clip(RenderParameter field, std::wstring const & value)
                    {
                    auto       document   = current_ . document;
                    auto const current    = scene::evaluate_scene_camera(document);
                    bool const near_plane = field == RenderParameter::CameraNear;
                    auto const meters     = scene::parse_distance_meters(utf8(value));
                    if (meters == (near_plane ? current . near_distance_m : current . far_distance_m))
                        {
                        return;
                        }
                    scene::set_camera_clip(document, near_plane, meters);
                    change(std::move(document), current_ . selection);
                    }

                void use_viewport_camera()
                    {
                    auto document = current_ . document;
                    scene::set_level_camera(document, camera_);
                    change(std::move(document), current_ . selection);
                    workspace_ . set_status(L"Set the level camera.");
                    }

                void change_environment(scene::Environment const & environment)
                    {
                    auto         document = current_ . document;
                    if (auto const * current = scene::authored_environment(document);
                        (current != nullptr ? *current : scene::Environment{}) == environment)
                        {
                        return;
                        }
                    scene::set_level_environment(document, *current_ . database, environment);
                    change(std::move(document), current_ . selection);
                    }

                void change_environment_number(RenderParameter field, std::wstring const & value)
                    {
                    auto const * active      = scene::authored_environment(current_ . document);
                    auto         environment = active ? *active : scene::Environment{};
                    float const  number      = number_from(value, std::numeric_limits <float>::max());
                    if (field == RenderParameter::EnvironmentStrength)
                        {
                        environment . strength = number;
                        }
                    else
                        {
                        environment . yaw_degrees = number;
                        }
                    change_environment(environment);
                    }

                void add(scene::EntityTemplate kind)
                    {
                    auto     document = current_ . document;
                    auto     database = *current_ . database;
                    XMFLOAT3 position{};
                    XMStoreFloat3(&position, XMLoadFloat3(&camera_ . position) + camera_ . forward() * 5.0F);
                    if (kind == scene::EntityTemplate::Group || kind == scene::EntityTemplate::Box || kind == scene::EntityTemplate::Column)
                        {
                        position . y = std::max(kind == scene::EntityTemplate::Box ? 0.5F : 0.0F, position . y);
                        }
                    Selection const selection{scene::create_entity(document, database, kind, position)};
                    if (database . records() . size() == current_ . database -> records() . size())
                        {
                        change(std::move(document), selection);
                        }
                    else
                        {
                        change_native_assets(std::move(database), {}, true, std::move(document), selection);
                        }
                    }

                void new_level()
                    {
                    auto document = scene::create_default_level(scene::evaluate_scene_camera(current_ . document));
                    scene::inherit_level_render_settings(document, project_render_settings());
                    if (native_project_)
                        {
                        auto const directory   = native_project_ -> levels_directory();
                        auto       name        = std::wstring(L"Untitled");
                        auto       destination = directory / (name + L".tlevel");
                        for (unsigned suffix = 2U; std::filesystem::exists(destination) ||
                                                  std::ranges::contains(
                                                                        native_levels_,
                                                                        destination,
                                                                        &scene::NativeLevelEntry::path
                                                                       ); ++suffix)
                            {
                            name        = std::format(L"Untitled {}", suffix);
                            destination = directory / (name + L".tlevel");
                            }
                        visit_level(assets::new_asset_id(), std::move(document), ParkedLevelFile{.name = name, .path = destination});
                        }
                    else
                        {
                        establish(std::move(document), L"Untitled", {}, {}, current_ . database, current_ . project_settings);
                        }
                    set_asset_catalog();
                    }

                void remove_selection()
                    {
                    int const index = selection_index();
                    if (index < 0)
                        {
                        return;
                        }
                    auto document = current_ . document;
                    scene::remove_entity(document, document . objects[index] . id);
                    change(std::move(document), {});
                    }

                void parent_selection(int const parent_index)
                    {
                    int const    index  = selection_index();
                    auto const & source = current_ . document . objects;
                    if (index < 0 || parent_index < -1 || (parent_index >= 0 && static_cast <std::size_t>(parent_index) >= source . size()))
                        {
                        return;
                        }
                    auto const parent = parent_index < 0 ? 0ULL : source[parent_index] . id;
                    if (source[index] . parent == parent)
                        {
                        return;
                        }
                    auto document = current_ . document;
                    scene::reparent(document, source[index] . id, parent);
                    change(std::move(document), current_ . selection);
                    }

                void capture()
                    {
                    auto const index = static_cast <unsigned>(frame_ . output);
                    auto const shadow_name = techniques[static_cast <unsigned>(frame_ . technique)] . file_stem;
                    auto const path = window_ . select_capture(name_ + L"-" + shadow_name + L"-" + outputs[index] . file_stem + L".png");
                    SIZE const size = window_ . viewport_size();
                    if (path . empty() || size . cx <= 0 || size . cy <= 0)
                        {
                        return;
                        }
                    auto const width  = static_cast <unsigned>(size . cx);
                    auto const height = static_cast <unsigned>(size . cy);
                    renderer_ . resize(width, height);
                    renderer_ . draw(camera_, frame_);
                    platform::write_png(path, width, height, renderer_ . capture());
                    workspace_ . set_status(L"Saved " + path . filename() . wstring());
                    overlay_dirty_ = true;
                    }

                void dispatch(Event const & event)
                    {
                    if (transition_prompt_ || (event . scene_session && event . scene_session != scene_session_))
                        {
                        return;
                        }
                    finish_move(false);
                    switch (event . action)
                        {
                        case Action::Open:
                            workspace_ . show_open_menu();
                            break;
                        case Action::AddMenu:
                            workspace_ . show_add_menu();
                            break;
                        case Action::LayoutMenu:
                            workspace_ . show_layout_menu();
                            break;
                        case Action::ViewModeMenu:
                            workspace_ . show_view_picker();
                            break;
                        case Action::ToggleViewportFocus:
                            workspace_ . toggle_viewport_focus();
                            break;
                        case Action::SearchOutliner:
                            workspace_ . search_outliner();
                            break;
                        case Action::SaveWorkspaceLayout:
                            preferences_ . workspace = workspace_ . layout_preferences();
                            save_preferences();
                            break;
                        case Action::FrameSelection:
                            frame_selection();
                            break;
                        case Action::ToggleObjectVisibility:
                            toggle_object_visibility(event . scene_session ? selection_index({event . entity}) : event . index);
                            break;
                        case Action::ShowAllObjects:
                            change_viewport_visibility({});
                            break;
                        case Action::OpenFile:
                            if (auto path = window_ . select_scene(); !path . empty())
                                {
                                if (scene::is_gltf(path))
                                    {
                                    begin_native_import(path, assets::AssetKind::StaticMesh);
                                    break;
                                    }
                                auto const absolute = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
                                auto const owner    = scene::is_native_project(absolute) ?
                                                          std::optional(absolute) :
                                                          scene::find_native_project(absolute);
                                auto complete = [this, path = std::move(path)] { open(path); };
                                if (scene::is_native_project(absolute) || !owner || *owner != project_path_)
                                    {
                                    finish_before_project_change(std::move(complete));
                                    }
                                else
                                    {
                                    complete();
                                    }
                                }
                            break;
                        case Action::NewScene:
                            if (native_project_)
                                {
                                new_level();
                                }
                            else
                                {
                                finish_before_leaving([this] { new_level(); });
                                }
                            break;
                        case Action::ProjectScenes:
                            workspace_ . show_project_scenes(project_, active_scene_, event . index != 0);
                            break;
                        case Action::ShowOutliner:
                            workspace_ . show_asset_browser(false);
                            break;
                        case Action::ShowAssets:
                            workspace_ . toggle_asset_browser();
                            break;
                        case Action::ToggleOutputLog:
                            workspace_ . toggle_output_log();
                            break;
                        case Action::ToggleDiagnostics:
                            workspace_ . toggle_diagnostics();
                            break;
                        case Action::OpenProjectScene:
                            if (event . index >= 0 && static_cast <std::size_t>(event . index) < project_ . scenes . size())
                                {
                                open(project_ . scenes[event . index]);
                                }
                            break;
                        case Action::CloseProjectSceneTab:
                            {
                            auto const index   = event . index;
                            auto const closing = active_scene_;
                            if (index >= 0 && static_cast <std::size_t>(index) < project_ . scenes . size())
                                {
                                open(project_ . scenes[index]);
                                }
                            else
                                {
                                if (!native_project_ && dirty())
                                    {
                                    finish_before_leaving(
                                                          [this, closing]
                                                              {
                                                              new_level();
                                                              workspace_ . hide_project_scene_tab(closing);
                                                              }
                                                         );
                                    break;
                                    }
                                new_level();
                                }
                            workspace_ . hide_project_scene_tab(closing);
                            }
                            break;
                        case Action::Save:
                            save(false);
                            break;
                        case Action::SaveAs:
                            save(true);
                            break;
                        case Action::SaveProject:
                            save_project();
                            break;
                        case Action::Close:
                            finish_before_project_change([this] { closed_ = true; });
                            break;
                        case Action::Undo:
                            restore(scene::HistoryDirection::Undo);
                            break;
                        case Action::Redo:
                            restore(scene::HistoryDirection::Redo);
                            break;
                        case Action::SelectTool:
                        case Action::MoveTool:
                        case Action::RotateTool:
                        case Action::ScaleTool:
                            if (event . action == Action::MoveTool)
                                {
                                transform_tool_ = TransformTool::Move;
                                }
                            else if (event . action == Action::RotateTool)
                                {
                                transform_tool_ = TransformTool::Rotate;
                                }
                            else if (event . action == Action::ScaleTool)
                                {
                                transform_tool_ = TransformTool::Scale;
                                }
                            else
                                {
                                transform_tool_ = TransformTool::Select;
                                }
                            workspace_ . set_status({});
                            sync_view();
                            overlay_dirty_ = true;
                            window_ . focus_scene();
                            break;
                        case Action::ToggleTransformSpace:
                        case Action::ToggleTransformSnap:
                            if (transform_tool_ != TransformTool::Select)
                                {
                                if (event . action == Action::ToggleTransformSpace)
                                    {
                                    local_transform_ = !local_transform_;
                                    }
                                else
                                    {
                                    snap_transform_ = !snap_transform_;
                                    }
                                workspace_ . set_transform_options(local_transform_, snap_transform_);
                                workspace_ . set_status({});
                                overlay_dirty_ = true;
                                window_ . focus_scene();
                                }
                            break;
                        case Action::AddGroup:
                            add(scene::EntityTemplate::Group);
                            break;
                        case Action::ChooseParent:
                            workspace_ . show_parent_menu(current_ . document, selection_index());
                            break;
                        case Action::SetParent:
                            parent_selection(event . index);
                            break;
                        case Action::AddBox:
                            add(scene::EntityTemplate::Box);
                            break;
                        case Action::AddColumn:
                            add(scene::EntityTemplate::Column);
                            break;
                        case Action::AddPointLight:
                            add(scene::EntityTemplate::PointLight);
                            break;
                        case Action::AddSpotLight:
                            add(scene::EntityTemplate::SpotLight);
                            break;
                        case Action::DeleteObject:
                            remove_selection();
                            break;
                        case Action::SelectObject:
                            if (selection_index({event . entity}) >= 0)
                                {
                                select({event . entity});
                                }
                            break;
                        case Action::UseCamera:
                            use_viewport_camera();
                            break;
                        case Action::Capture:
                            capture();
                            break;
                        case Action::Inspector:
                            workspace_ . show_panel(Workspace::Panel::Inspector);
                            break;
                        case Action::Settings:
                            workspace_ . show_panel(Workspace::Panel::SceneSettings);
                            break;
                        case Action::EditorSettings:
                            workspace_ . show_preferences(
                                                          preferences_,
                                                          [this](EditorPreferences preferences)
                                                              {
                                                              ui_callbacks_ . emplace_back(
                                                                                           [this, preferences]() mutable
                                                                                               {
                                                                                               preferences . workspace = preferences_ .
                                                                                                       workspace;
                                                                                               preferences_ = preferences;
                                                                                               apply_editor_preferences();
                                                                                               }
                                                                                          );
                                                              }
                                                         );
                            break;
                        case Action::EngineSettings:
                            workspace_ . show_engine_preferences();
                            break;
                        case Action::ProjectSettings:
                            if (native_project_)
                                {
                                workspace_ . show_project_settings(
                                                                   project_render_settings(),
                                                                   [this](scene::ProjectRenderSettings settings)
                                                                       {
                                                                       ui_callbacks_ . emplace_back(
                                                                            [this, settings = std::move(settings)]() mutable
                                                                                {
                                                                                change_project_settings(std::move(settings));
                                                                                }
                                                                           );
                                                                       }
                                                                  );
                                }
                            else
                                {
                                workspace_ . set_status(L"Save a project before editing its settings.");
                                }
                            break;
                        case Action::EditLevelSetting:
                            change_level_setting(static_cast <std::size_t>(event . index), event . value);
                            break;
                        case Action::ResetLevelSetting:
                            change_level_setting(static_cast <std::size_t>(event . index), std::nullopt);
                            break;
                        case Action::SetOutput:
                            if (static_cast <unsigned>(event . index) < outputs . size())
                                {
                                auto frame     = frame_;
                                frame . output = static_cast <Output>(event . index);
                                if (renderer::frame_needs_ray_scene(frame) && !renderer::frame_needs_ray_scene(frame_))
                                    {
                                    publish_scene(current_ . document, true);
                                    }
                                if (frame_ . output != frame . output && core::log_enabled(core::LogLevel::Debug))
                                    {
                                    core::log_format(
                                                     core::LogLevel::Debug,
                                                     "editor",
                                                     "Viewport view: {}",
                                                     utf8(outputs[event . index] . name)
                                                    );
                                    }
                                frame_       = frame;
                                scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                                workspace_ . set_status({});
                                sync_view();
                                }
                            break;
                        case Action::ChooseEnvironment:
                            if (auto source = window_ . select_environment(); !source . empty())
                                {
                                begin_native_import(source, assets::AssetKind::EnvironmentTexture, {}, true);
                                }
                            break;
                        case Action::ClearEnvironment:
                            change_environment({});
                            break;
                        case Action::ResetSettings:
                            {
                            if (current_ . document . render_overrides . none())
                                {
                                break;
                                }
                            auto document = current_ . document;
                            document . render_overrides . reset();
                            scene::inherit_level_render_settings(document, project_render_settings());
                            change(std::move(document), current_ . selection, false);
                            break;
                            }
                        case Action::CommitRenderParameter:
                            {
                            auto const field = static_cast <RenderParameter>(event . index);
                            if (field == RenderParameter::EnvironmentStrength || field == RenderParameter::EnvironmentYaw)
                                {
                                change_environment_number(field, event . value);
                                }
                            else if (field == RenderParameter::CameraNear || field == RenderParameter::CameraFar)
                                {
                                change_camera_clip(field, event . value);
                                }
                            break;
                            }
                        case Action::Bookmark:
                            bookmark_ = camera_;
                            workspace_ . set_status(L"Camera bookmarked.");
                            break;
                        case Action::RestoreCamera:
                        case Action::ResetCamera:
                            camera_ = event . action == Action::RestoreCamera ?
                                          bookmark_ :
                                          scene::evaluate_scene_camera(current_ . document);
                            renderer_ . reset_surface_history();
                            scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                            break;
                        }
                    }

                void handle_keys()
                    {
                    for (unsigned index = 0U; index < std::min(viewport_outputs . size(), std::size_t{9ULL}); ++index)
                        {
                        if (window_ . take_key('1' + index))
                            {
                            dispatch({.action = Action::SetOutput, .index = static_cast <int>(viewport_outputs[index])});
                            }
                        }
                    for (auto const & command : viewport_shortcuts())
                        {
                        if (window_ . take_key(command . key))
                            {
                            dispatch({.action = command . action, .index = command . action == Action::ToggleObjectVisibility ? selection_index() : 0});
                            }
                        }
                    if (window_ . take_key(VK_ESCAPE))
                        {
                        finish_move(true);
                        }
                    }

                bool update_camera(float const seconds)
                    {
                    auto const   mouse = window_ . take_mouse_delta();
                    auto const * focus = workspace_ . semantic_tree() . focused();
                    if (focus && focus -> role == ui::Role::TextField)
                        {
                        return false;
                        }
                    auto const key_axis = [this](int const positive, int const negative)
                        {
                        return (window_ . down(positive) ? 1.0F : 0.0F) - (window_ . down(negative) ? 1.0F : 0.0F);
                        };
                    float const forward = key_axis('W', 'S');
                    float const right   = key_axis('D', 'A');
                    float const up      = key_axis('E', 'Q');
                    if (move_ || (mouse . x == 0 && mouse . y == 0 && forward == 0.0F && right == 0.0F && up == 0.0F))
                        {
                        return false;
                        }
                    float const speed = preferences_ . camera_speed_mps * (seconds * (window_ . down(VK_SHIFT) ? 3.0F : 1.0F));
                    camera_ . turn(static_cast <float>(mouse . x) * 0.0035F, static_cast <float>(-mouse . y) * 0.0035F);
                    camera_ . move(forward * speed, right * speed, up * speed);
                    return true;
                    }

                void handle_pointer(platform::PointerEvent event, SIZE size)
                    {
                    XMFLOAT2 const pixel{static_cast <float>(event . point . x), static_cast <float>(event . point . y)};
                    XMFLOAT2 const viewport{static_cast <float>(size . cx), static_cast <float>(size . cy)};
                    if (event . phase == PointerPhase::Cancel)
                        {
                        finish_move(true);
                        }
                    else if (event . phase == PointerPhase::Press)
                        {
                        if (frame_ . output == Output::ShadowMap)
                            {
                            workspace_ . set_status(L"The shadow map uses the light's view. Select objects in the Outliner.");
                            return;
                            }
                        if (auto const gizmo = viewport_gizmo(viewport))
                            {
                            if (begin_gizmo_drag(*gizmo, pixel, viewport))
                                {
                                return;
                                }
                            }
                        select(
                               {
                               pick_object(
                                           viewport_world_,
                                           camera_,
                                           pixel . x,
                                           pixel . y,
                                           viewport . x,
                                           viewport . y
                                          )
                               }
                              );
                        if (transform_tool_ == TransformTool::Move)
                            {
                            if (auto const gizmo = viewport_gizmo(viewport))
                                {
                                begin_plane_drag(*gizmo, pixel, viewport);
                                }
                            }
                        }
                    else if (move_)
                        {
                        if (auto const next = drag_delta(*move_, pixel, viewport);
                            next && distinct_drag_delta(*next, move_ -> last_delta))
                            {
                            update_move(*next);
                            }
                        if (event . phase == PointerPhase::Release)
                            {
                            finish_move(false);
                            }
                        }
                    }

                void start_drag(TransformGizmo const & gizmo, DragConstraint constraint)
                    {
                    move_ = Move{
                            .before = current_,
                            .entity = current_ . selection . id,
                            .constraint = constraint,
                            .object_start = gizmo . origin,
                            .world_start = *selection_world_,
                            .span_m = gizmo . span_m
                            };
                    overlay_dirty_ = true;
                    }

                void begin_plane_drag(TransformGizmo const & gizmo, XMFLOAT2 pixel, XMFLOAT2 viewport)
                    {
                    auto const & normal = gizmo . axes[1ULL] . direction;
                    if (auto const start = viewport_plane_point(camera_, pixel, viewport, gizmo . origin, normal))
                        {
                        start_drag(gizmo, PlaneDrag{.start = *start, .normal = normal, .x = gizmo . axes[0ULL] . direction, .z = gizmo . axes[2ULL] . direction});
                        }
                    }

                bool begin_gizmo_drag(TransformGizmo const & gizmo, XMFLOAT2 pixel, XMFLOAT2 viewport)
                    {
                    if (transform_tool_ == TransformTool::Rotate)
                        {
                        auto const rotation = begin_rotation_drag(gizmo, camera_, pixel, viewport);
                        if (!rotation)
                            {
                            return false;
                            }
                        start_drag(gizmo, *rotation);
                        }
                    else if (hit_gizmo_center(gizmo, pixel))
                        {
                        if (transform_tool_ == TransformTool::Scale)
                            {
                            start_drag(gizmo, UniformScaleDrag{pixel . y});
                            }
                        else
                            {
                            begin_plane_drag(gizmo, pixel, viewport);
                            }
                        }
                    else if (auto const axis = begin_axis_drag(gizmo, camera_, pixel, viewport))
                        {
                        start_drag(gizmo, *axis);
                        }
                    else
                        {
                        return false;
                        }
                    return true;
                    }

                std::optional <XMFLOAT3> drag_delta(Move const & move, XMFLOAT2 pixel, XMFLOAT2 viewport) const
                    {
                    auto const snap = [&](float const value, float const step)
                        {
                        return snap_transform_ ? std::round(value / step) * step : value;
                        };
                    auto const scale_delta = [&](float const factor_delta)
                        {
                        auto const min_delta = snap_transform_ ? -0.9F : -0.99F;
                        return XMFLOAT3{std::max(min_delta, snap(factor_delta, 0.1F)), 0.0F, 0.0F};
                        };
                    if (auto const * rotation = std::get_if <RotationDrag>(&move . constraint))
                        {
                        auto const angle = rotation_drag_angle(*rotation, move . object_start, camera_, pixel, viewport);
                        return angle ? std::optional{XMFLOAT3{snap(*angle, 15.0F), 0.0F, 0.0F}} : std::nullopt;
                        }
                    if (auto const * uniform = std::get_if <UniformScaleDrag>(&move . constraint))
                        {
                        return scale_delta((uniform -> start_y - pixel . y) / 74.0F);
                        }
                    auto const stored_delta = [](FXMVECTOR delta)
                        {
                        XMFLOAT3 result{};
                        XMStoreFloat3(&result, delta);
                        return result;
                        };
                    if (auto const * axis = std::get_if <AxisDrag>(&move . constraint))
                        {
                        auto const distance = axis_drag_distance(*axis, move . object_start, camera_, pixel, viewport);
                        if (!distance)
                            {
                            return std::nullopt;
                            }
                        if (transform_tool_ == TransformTool::Scale)
                            {
                            return scale_delta(*distance / move . span_m);
                            }
                        return stored_delta(XMLoadFloat3(&axis -> direction) * snap(*distance, 0.25F));
                        }
                    auto const & plane = std::get <PlaneDrag>(move . constraint);
                    auto const   hit   = viewport_plane_point(camera_, pixel, viewport, move . object_start, plane . normal);
                    if (!hit)
                        {
                        return std::nullopt;
                        }
                    auto const offset = XMLoadFloat3(&*hit) - XMLoadFloat3(&plane . start);
                    auto const x      = XMLoadFloat3(&plane . x);
                    auto const z      = XMLoadFloat3(&plane . z);
                    auto const step   = [&](FXMVECTOR axis) { return snap(XMVectorGetX(XMVector3Dot(offset, axis)), .25F); };
                    return stored_delta(x * step(x) + z * step(z));
                    }

                void update_move(XMFLOAT3 delta)
                    {
                    int const index = selection_index({move_ -> entity});
                    if (index < 0)
                        {
                        return;
                        }
                    try
                        {
                        bool const changed  = distinct_drag_delta(delta, {});
                        auto       document = move_ -> before . document;
                        auto const space    = local_transform_ ? scene::TransformSpace::Local : scene::TransformSpace::World;
                        auto const axis     = move_ -> active_axis();
                        XMFLOAT3   world{};
                        XMStoreFloat3(&world, XMLoadFloat3(&move_ -> object_start) + XMLoadFloat3(&delta));
                        auto const factor = 1.0F + delta . x;
                        if (changed)
                            {
                            if (transform_tool_ == TransformTool::Move)
                                {
                                scene::set_world_position(document, move_ -> entity, world);
                                }
                            else if (transform_tool_ == TransformTool::Rotate)
                                {
                                scene::rotate_entity(document, move_ -> entity, *axis, delta . x, space);
                                }
                            else
                                {
                                std::array factors{factor, factor, factor};
                                if (axis)
                                    {
                                    factors . fill(1.F);
                                    factors[*axis] = factor;
                                    }
                                scene::scale_entity(document, move_ -> entity, {factors[0ULL], factors[1ULL], factors[2ULL]}, space);
                                }
                            }
                        publish_scene(document, renderer::frame_needs_ray_scene(frame_));
                        current_ . document = std::move(document);
                        move_ -> last_delta = changed ? delta : XMFLOAT3{};
                        move_ -> changed    = changed;
                        sync_outline(index);
                        workspace_ . update_drag(current_ . document . objects[index], dirty());
                        auto const mode   = local_transform_ ? L"Local" : L"World";
                        auto const handle = axis ?
                                                std::wstring(1ULL, L"XYZ"[*axis]) :
                                                transform_tool_ == TransformTool::Move ?
                                                    L"XZ" :
                                                    L"XYZ";
                        if (transform_tool_ == TransformTool::Move)
                            {
                            auto const format = [&](float const meters)
                                {
                                return scene::format_distance_meters(meters, preferences_ . always_meters);
                                };
                            workspace_ . set_status(
                                                    std::format(
                                                                L"{} {}    World position  X {}   Y {}   Z {}",
                                                                mode,
                                                                handle,
                                                                format(world . x),
                                                                format(world . y),
                                                                format(world . z)
                                                               )
                                                   );
                            }
                        else if (transform_tool_ == TransformTool::Rotate)
                            {
                            workspace_ . set_status(std::format(L"{} {}    Rotate {:.2f}°", mode, handle, delta . x));
                            }
                        else
                            {
                            workspace_ . set_status(std::format(L"{} {}    Scale {:.3g}×", mode, handle, factor));
                            }
                        scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
                        }
                    catch (std::exception const & error)
                        {
                        workspace_ . set_status(wide(error . what()));
                        }
                    }

                void finish_move(bool const cancel)
                    {
                    if (!move_)
                        {
                        return;
                        }
                    if (cancel && move_ -> changed)
                        {
                        publish_scene(move_ -> before . document, renderer::frame_needs_ray_scene(frame_));
                        }
                    auto move = std::move(*move_);
                    move_ . reset();
                    if (cancel && move . changed)
                        {
                        current_ = std::move(move . before);
                        }
                    else if (move . changed)
                        {
                        history_ . commit_preview(current_, std::move(move . before));
                        }
                    workspace_ . set_status({});
                    sync_document();
                    overlay_dirty_ = true;
                    }

                platform::Window window_;
                Workspace workspace_;
                platform::UiAutomation automation_;
                graphics::Device graphics_;
                platform::SystemUtilization utilization_;
                Renderer renderer_;
                ui::D3D12Compositor compositor_;
                AssetThumbnails thumbnails_;
                std::vector <Event> window_events_;
                std::vector <std::function <void()>> ui_callbacks_;
                Edit current_;
                scene::AuthoringHistory history_;
                std::unordered_map <assets::AssetId, ParkedLevelFile, assets::AssetIdHash> parked_files_;
                std::optional <Move> move_;
                std::optional <Bounds> selection_bounds_;
                std::optional <XMFLOAT4X4> selection_world_;
                std::vector <OverlayTriangle> overlay_;
                std::unordered_set <scene::EntityId> hidden_objects_;
                ViewportScene viewport_scene_;
                scene::EvaluatedWorld viewport_world_;
                Camera camera_, bookmark_;
                std::filesystem::path path_;
                std::filesystem::path active_scene_, project_path_;
                ProjectLevels project_;
                std::unique_ptr <scene::NativeProject> native_project_;
                std::optional <scene::NativeLevelSnapshot> native_level_;
                std::vector <scene::NativeLevelEntry> native_levels_;
                scene::ProjectAssetRevisions native_revisions_;
                std::optional <PendingNativeImport> pending_native_import_;
                std::shared_ptr <assets::AssetDatabase const> saved_database_;
                std::shared_ptr <scene::ProjectRenderSettings const> saved_project_settings_;
                std::uint64_t scene_session_ = 0ULL;
                std::wstring name_;
                std::uint64_t saved_revision_ = 0ULL;
                FrameOptions frame_;
                EditorPreferences preferences_;
                std::filesystem::path preferences_path_;
                TransformTool transform_tool_ = TransformTool::Select;
                bool local_transform_ = false;
                bool snap_transform_ = false;
                ui::Dirty scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
                SIZE scene_extent_{};
                std::uint64_t scene_submission_ = 0ULL;
                bool overlay_dirty_ = true;
                bool present_dirty_ = true;
                bool scene_waits_for_ui_ = false;
                bool transition_prompt_ = false;
                bool closed_ = false;
                bool no_ao_override_ = false;
            };
        } // namespace

    void run(
            std::filesystem::path const & assets,
            std::filesystem::path const & scene,
            bool const                    warp,
            bool const                    validation,
            bool const                    ambient_occlusion,
            std::filesystem::path const & ui_script
            )
        {
        Editor(assets, scene, warp, validation, ambient_occlusion) . run(ui_script);
        }
    } // namespace tajs::editor
