#include "tests/support/editor_viewports.h"
#include "tests/support/path_inspection.h"
#include <iostream>
#include "tests/support/environment.h"
#include "tests/support/mesh_grid.h"
#include "tests/support/render_fixture.h"
#include "editor/editor_windows.h"
#include "editor/scene_viewport.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/residency.h"
#include "engine/platform/image.h"
#include "engine/project/project_authoring_session.h"

namespace {
using namespace tajs;
using test::require;
using test::SceneViewport;
using graphics::MemorySubsystem;
using Clock = std::chrono::steady_clock;

// Like native_editor.begin_press, accommodate an unattended launcher that
// cannot transfer foreground activation. Never click through another window.
void focus(SceneViewport view) {
    auto       window = view.host.window.handle();
    auto const active = [&] { return platform::Window::presentable_foreground() == window && GetActiveWindow() == window; };
    SetForegroundWindow(window);
    if (active()) {
        return;
    }
    RECT  bounds{};
    POINT previous{};
    require(GetWindowRect(window, &bounds) && GetCursorPos(&previous), "Cannot locate viewport");
    POINT const    caption{(bounds.left + bounds.right) / 2, bounds.top + 20};
    constexpr auto flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    require(SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, flags), "Cannot raise test window");
    INPUT click[2]{};
    click[0].type = click[1].type = INPUT_MOUSE;
    click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    bool const sent = SetCursorPos(caption.x, caption.y) && WindowFromPoint(caption) == window && SendInput(2, click, sizeof(INPUT)) == 2;
    // Let the click activate the test application before selecting a view.
    // The detached sibling can still own the thread's pending activation.
    // A second foreground request before that handoff can win briefly and
    // return us to the wrong view on the next editor tick.
    auto const deadline = Clock::now() + std::chrono::seconds(2);
    while (sent && Clock::now() < deadline) {
        if (!view.host.window.poll(true))
            break;
        auto const foreground = platform::Window::presentable_foreground();
        if (foreground && GetWindowThreadProcessId(foreground, nullptr) == GetCurrentThreadId()) {
            if (foreground != window) {
                SetForegroundWindow(window);
            }
            if (active()) {
                break;
            }
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 25, QS_ALLINPUT);
    }
    SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, flags);
    SetCursorPos(previous.x, previous.y);
    require(sent && active(), std::format("Failed to focus test window {} click sent {}", view.host.host, sent));
}

void exercise_pair(test::ViewportProbe const& probe) {
    test::TestDirectory temp;
    auto const          path = temp.path() / "Pair" / "Pair.tproject";
    {
        scene::ProjectAuthoringSession project;
        auto                           id = project.add_scene({}, "Main", {}, {}, true);
        ASSERT_EQ(project.publish_new_project(path, "Pair", id), id);
    }
    auto const start = Clock::now();
    test::run_viewport_editor(test::shader_assets(), path, [&](graphics::Device& device, SceneViewport main, SceneViewport detached) {
        require(Clock::now() - start < std::chrono::seconds(18), "Timed out waiting for the viewport transition");
        return probe(device, main, detached);
    });
}

// Feed a controlled evaluated Scene through the same publication used by
// placement previews. Both native windows use the ordinary editor scheduler.
void preview(SceneViewport view, scene::RenderWorldSnapshot const& world, renderer::FrameOptions frame) {
    auto target = view.viewport.render_view();
    view.view.camera = world.camera;
    view.view.framed = true;
    view.viewport.refresh({}, {}, view.view, frame, target->shaders, target->resources);
    view.viewport.set_drag_world(&world, 1);
}

scene::RenderWorldSnapshot streaming_grid(float texture_scale) {
    auto  world = test::world();
    auto& row = world.sections.emplace_back(test::section(7));
    row.mesh = test::grid();
    row.material.double_sided = true;
    row.material.normal_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 128)})});
    row.material.normal_texture.transform.scale = {texture_scale, texture_scale};
    row.bounds = world.bounds = test::bounds(row);
    world.camera.position = {0, 0, -25};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 128;
    return world;
}

renderer::FrameOptions grid_frame() {
    renderer::FrameOptions coarse{.technique = renderer::Technique::Off, .output = renderer::Output::Lighting, .ambient_occlusion = false};
    coarse.static_mesh_lod_error_pixels = .000001F;
    coarse.mesh_page_budget_kib = 1;
    coarse.material_mip_upload_kib = 4096;
    coarse.material_gpu_budget_mib = coarse.material_cpu_budget_mib = 8;
    return coarse;
}

TEST(EditorResidencyDesktop, InspectOnePathInEachView) {
    if (test::execute_in_fresh_process())
        return;
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    auto& object = world.sections.emplace_back(test::section(1));
    object.material.unlit = true;
    object.material.base_color = {.25F, .5F, .75F};
    world.bounds = object.bounds = test::bounds(object);
    auto configure = [&](SceneViewport view, bool reference) {
        renderer::FrameOptions frame;
        frame.path_transport = true;
        frame.path_scale = .5F;
        frame.reference_samples = frame.reference_bounces = 1;
        view.view.reference_override = reference;
        preview(view, world, frame);
        view.host.workspace.set_view(L"Main", L"Pair", false, editor::TransformTool::Select, view.viewport.frame(), {}, true);
    };
    unsigned      phase = 0;
    std::uint64_t sibling = 0;
    exercise_pair([&](graphics::Device&, SceneViewport main, SceneViewport detached) {
        if (!phase) {
            if (main.host.scene_image_id && detached.host.scene_image_id) {
                configure(main, false);
                configure(detached, true);
                ++phase;
            }
            return true;
        }
        auto        current = phase <= 2 ? main : detached;
        auto        peer = phase <= 2 ? detached : main;
        auto&       workspace = current.host.workspace;
        auto&       inspector = current.view.path_inspector;
        auto const* action = workspace.semantic_tree().find("viewport.inspect");
        if (phase % 2) {
            if (peer.viewport.path_samples() != 1 || current.viewport.path_samples() != 1 || !action ||
                action->label != L"Restart & inspect")
                return true;
            sibling = peer.viewport.render_view()->renderer->last_recorded_frame_id();
            auto click = [&](ui::Rect rect) {
                ui::Point const point{rect.x + rect.width * .5F, rect.y + rect.height * .5F};
                workspace.input({.type = ui::InputType::PointerDown, .position = point, .button = ui::PointerButton::Left});
                workspace.input({.type = ui::InputType::PointerUp, .position = point, .button = ui::PointerButton::Left});
            };
            click(action->bounds);
            require(inspector.armed, "Path inspection must arm before picking");
            click(workspace.viewport_rect());
            require(inspector.pending && !inspector.armed, "The next image click must request one sample");
            ++phase;
        } else if (auto const pinned = inspector.pinned) {
            require(pinned->path_inspection && action && action->label == L"Dismiss", "Expected a completed sample and dismissal");
            EXPECT_TRUE(workspace.semantic_tree().find("viewport.inspection.pixel"));
            EXPECT_EQ(pinned->plan.effective.output, phase == 2 ? renderer::Output::Lighting : renderer::Output::PathReference);
            EXPECT_EQ(pinned->path_sample_begin, 0U);
            EXPECT_EQ(pinned->path_samples_total, 1U);
            EXPECT_EQ(pinned->path_inspection->pixel, (std::array{pinned->render_width / 2, pinned->render_height / 2}));
            auto const& sample = *pinned->path_inspection;
            auto const& color = sample.term(renderer::TransportTerm::Unlit);
            std::cout << std::format("View {} raster={} base={} unlit={} raw={}\n", phase, sample.raster, sample.base_color[0], color[0],
                                     sample.radiance[0]);
            EXPECT_EQ(color, sample.base_color);
            EXPECT_EQ(color, sample.radiance);
            for (unsigned c = 0; c < 3; ++c)
                EXPECT_PRED2(test::matches_radiance, color[c], .25 * (c + 1));
            EXPECT_EQ(peer.viewport.render_view()->renderer->last_recorded_frame_id(), sibling);
            EXPECT_FALSE(peer.view.path_inspector.active());
            EXPECT_FALSE(current.viewport.frame().path_pixel);
            EXPECT_TRUE(workspace.semantic_tree().perform(action->id, ui::Action::Activate));
            EXPECT_FALSE(inspector.active());
            ++phase;
        }
        return phase < 5;
    });
    EXPECT_EQ(phase, 5U);
}

TEST(EditorResidencyDesktop, MinimizedReaderReleasesDetailAndRestoresItsCamera) {
    if (test::execute_in_fresh_process()) {
        return;
    }
    auto const world = streaming_grid(3.F);
    auto       close = world;
    close.camera.orthographic_width_m = close.camera.orthographic_height_m = 1;
    auto const coarse = grid_frame();
    auto       detail = coarse;
    detail.mesh_page_budget_kib = 14;
    enum { Start, Promote, Contend, FocusWins, FocusDetached, FocusMain, PriorityWins, Hidden, Restore, Done } step = Start;
    constexpr auto    materials = static_cast<size_t>(MemorySubsystem::Materials);
    std::uint64_t     first_frame = 0, old_page = 0;
    std::uint64_t     old_id = 0, full = 0, denied = 0;
    Clock::time_point hidden, switching;
    auto const        start = Clock::now();
    exercise_pair([&](graphics::Device& device, SceneViewport main, SceneViewport detached) {
        auto const* a = main.viewport.render_view().get();
        auto const* b = detached.viewport.render_view().get();
        auto const  memory = device.gpu_memory_snapshot();
        if (Clock::now() - start > std::chrono::seconds(12) && a && a->renderer && b && b->renderer) {
            auto const& pages = a->renderer->mesh_lods().paging;
            auto const& mips = b->renderer->material_mips();
            throw std::runtime_error(
                std::format("step {} focused {} {} pages {} denied {} committed {} streamed {} mip {} bytes {} details {} {}",
                            static_cast<int>(step), a->focused, b->focused, pages.resident, pages.device_denied, pages.committed_bytes,
                            mips.streamed, mips.resident_mip, memory.streaming.allocated_bytes, a->detail, b->detail));
        }
        switch (step) {
            case Start:
                if (!main.host.scene_image_id || !detached.host.scene_image_id)
                    break;
                require(a && b && a != b && main.host.window.handle() != detached.host.window.handle(),
                        "Expected independent native views");
                preview(main, world, coarse);
                preview(detached, close, coarse);
                step = Promote;
                break;
            case Promote:
                if (!b->renderer->material_mips().streamed || b->renderer->material_mips().resident_mip != 0 ||
                    !a->renderer->mesh_lods().paging.committed_bytes)
                    break;
                require(a->renderer->material_mips().requested_mip > 0, "Main view must not demand the promoted mip");
                full = memory.streaming.allocated_bytes;
                require(full > 512 * 512 * 4, "Missing actual texture promotion");
                device.set_streaming_allocation_limit(full);
                {
                    auto policy = memory.residency.policy;
                    policy.budgets[materials].priority = 2;
                    device.set_residency_policy(policy);
                }
                preview(main, world, detail);
                main.host.window.show();
                focus(main);
                step = Contend;
                break;
            case Contend:
                if (!a->focused || !a->renderer->mesh_lods().paging.device_denied)
                    break;
                require(!b->focused && b->renderer->material_mips().resident_mip == 0, "Background material priority lost to focus");
                // With equal priority the focused window must recover its
                // detail. Keep both cameras fixed throughout both reversals.
                device.set_residency_policy({});
                step = FocusWins;
                break;
            case FocusWins:
            case FocusMain: {
                if (!a->renderer->mesh_lods().paging.resident || b->renderer->material_mips().resident_mip != 3)
                    break;
                require(a->focused && !b->focused && memory.streaming.allocated_bytes < full, "Focus did not break the tie");
                if (step == FocusWins) {
                    switching = Clock::now();
                    denied = memory.streaming.denials;
                    focus(detached);
                    step = FocusDetached;
                    break;
                }
                RecordProperty("focus_round_trip_ms",
                               static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - switching).count()));
                RecordProperty("focus_denials", static_cast<int>(memory.streaming.denials - denied));
                old_page = main.host.scene_image_id;
                auto policy = memory.residency.policy;
                policy.budgets[materials].priority = 2;
                device.set_residency_policy(policy);
                step = PriorityWins;
                break;
            }
            case FocusDetached:
                if (b->renderer->material_mips().resident_mip != 0)
                    break;
                require(b->focused && !a->focused && !a->renderer->mesh_lods().paging.resident, "Detached view failed to regain detail");
                focus(main);
                step = FocusMain;
                break;
            case PriorityWins:
                if (b->renderer->material_mips().resident_mip != 0 || main.host.scene_image_id == old_page)
                    break;
                require(a->focused && !b->focused && !a->renderer->mesh_lods().paging.resident, "Priority did not outrank focus");
                require(memory.streaming.allocated_bytes == full && memory.streaming.peak_allocated_bytes <= full,
                        "Streaming range ceiling was exceeded during handoff");
                if (!first_frame)
                    first_frame = detached.host.scene_image_id;
                if (first_frame == detached.host.scene_image_id)
                    break;
                old_id = detached.host.scene_renderer_id;
                hidden = Clock::now();
                denied = memory.streaming.denials;
                ShowWindow(detached.host.window.handle(), SW_MINIMIZE);
                step = Hidden;
                break;
            case Hidden: {
                require(!detached.host.window.presentable(), "Detached window did not minimize");
                if (Clock::now() - hidden >= std::chrono::seconds(4))
                    throw std::runtime_error(std::format(
                        "Blocked after minimize: detached {} live {} held {} retries {} focused {} denied {} pending {} mip {} requested {} stage {}",
                        b != nullptr, memory.streaming.allocated_bytes, memory.streaming.pending_retirement_bytes,
                        memory.streaming.denials - denied, a->focused, a->renderer->mesh_lods().paging.device_denied,
                        graphics::pending_residency_demand(device.native()).any(), a->renderer->material_mips().resident_mip,
                        a->renderer->material_mips().requested_mip, a->detail));
                if (a->renderer->mesh_lods().paging.resident != 1)
                    break;
                // The visible page may itself have queued holds. Every
                // remaining streaming byte must belong to the mesh.
                auto const& mesh = memory.subsystem(MemorySubsystem::MeshPages);
                require(memory.streaming.allocated_bytes < full && memory.streaming.allocated_bytes == mesh.allocated_bytes,
                        "Old mip backing still charged");
                EXPECT_EQ(memory.streaming.pending_retirement_bytes, mesh.pending_retirement_bytes);
                RecordProperty("before_bytes", std::to_string(full));
                RecordProperty("after_bytes", std::to_string(memory.streaming.allocated_bytes));
                require(!b, "Hidden view retained its render lease");
                RecordProperty("handoff_ms",
                               static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - hidden).count()));
                RecordProperty("denied_retries", static_cast<int>(memory.streaming.denials - denied));
                ShowWindow(detached.host.window.handle(), SW_RESTORE);
                focus(detached);
                step = Restore;
                break;
            }
            case Restore:
                if (!b || !b->renderer || !b->focused || !detached.host.scene_image_id || detached.host.scene_renderer_id == old_id)
                    break;
                EXPECT_EQ(detached.view.camera.orthographic_width_m, 1.F);
                EXPECT_FALSE(a->focused);
                EXPECT_EQ(a->renderer->mesh_lods().paging.resident, 1U);
                step = Done;
                return false;
            case Done:
                return false;
        }
        return true;
    });
    EXPECT_EQ(step, Done);
}

TEST(EditorResidencyDesktop, DeniedShadowRecordingLeavesOtherWindowRunning) {
    if (test::execute_in_fresh_process())
        return;
    auto const grid = streaming_grid(.01F);
    auto       grid_options = grid_frame();
    auto const level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto       world = scene::extract_render_world(level.document, level.assets);
    auto const normal = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({256, 256, std::vector<std::uint8_t>(256 * 256 * 4, 132)})});
    for (auto& row : world.sections) {
        row.material.normal_texture.image = normal;
        row.material.normal_texture.transform.scale = {.01F, .01F};
    }
    auto frame = renderer::frame_options(level.render_settings);
    frame.technique = renderer::Technique::Hard;
    frame.ambient_occlusion = false;
    frame.material_mip_upload_kib = grid_options.material_mip_upload_kib;
    frame.material_gpu_budget_mib = frame.material_cpu_budget_mib = 8;
    constexpr auto materials = static_cast<size_t>(MemorySubsystem::Materials);
    constexpr auto shadows = static_cast<size_t>(MemorySubsystem::Shadows);
    enum { Start, Promote, Deny, Progress, Retry, Resize, Recover, Done } step = Start;
    std::uint64_t  streaming_limit = 0;
    unsigned       progress_frames = 0;
    std::uint64_t  before = 0, denied = 0, prior_submission = 0;
    unsigned       original_width = 0;
    constexpr auto frames = static_cast<size_t>(MemorySubsystem::FrameTargets);
    exercise_pair([&](graphics::Device& device, SceneViewport main, SceneViewport detached) {
        auto const  memory = device.gpu_memory_snapshot();
        auto const* peer = main.viewport.render_view().get();
        auto const* target = detached.viewport.render_view().get();
        if (step == Start && main.host.scene_image_id && detached.host.scene_image_id) {
            preview(main, grid, grid_options);
            main.host.window.show();
            focus(main);
            step = Promote;
        } else if (step == Promote && peer && peer->focused && peer->renderer && peer->renderer->material_mips().streamed &&
                   peer->renderer->material_mips().resident_mip == 0) {
            // Either promotion fits on its own. Keep the larger one live so the
            // second reader must wait for capacity before recording fails.
            require(memory.streaming.allocated_bytes > 512 * 512 * 4 && !peer->renderer->mesh_lods().paging.resident,
                    "Expected the main texture at full detail with only coarse geometry");
            streaming_limit = memory.streaming.limit_bytes;
            device.set_streaming_allocation_limit(memory.streaming.allocated_bytes);
            auto policy = memory.residency.policy;
            policy.budgets[materials].priority = 2;
            // Room for the projection table but not the first depth array.
            policy.budgets[shadows].hard_bytes = memory.subsystems[shadows].allocated_bytes + (128U << 10);
            device.set_residency_policy(policy);
            denied = memory.residency.denied[shadows];
            preview(detached, world, frame);
            step = Deny;
        } else if (step == Deny && memory.residency.denied[shadows] > denied) {
            require(target->pipelines == renderer::PipelinePreparation::State::Failed && !target->pending_world,
                    "Expected denial while recording, after successful World publication");
            EXPECT_NE(target->detail.find("local shadow depth array"), std::string::npos) << target->detail;
            auto const& mips = target->renderer->material_mips();
            require(mips.streamed == 1 && mips.requested_mip == 0 && mips.resident_mip > 0 && mips.gpu_admission_blocked &&
                        mips.shortfall == graphics::ResidencyShortfall::Device,
                    "Expected a denied texture promotion in the failed viewport");
            // The last prepare remains observable. Its failed reader can no
            // longer make other views yield while waiting for explicit Retry.
            EXPECT_FALSE(graphics::pending_residency_demand(device.native()).device[materials]);
            EXPECT_FALSE(graphics::residency_pressure(device.native(), peer->renderer->diagnostics_id()).yield(MemorySubsystem::MeshPages));
            device.set_streaming_allocation_limit(streaming_limit);
            before = main.host.scene_image_id;
            prior_submission = detached.host.submission;
            detached.view.camera.position.x += .1F;
            detached.viewport.camera_moved();
            grid_options.mesh_page_budget_kib = 14;
            preview(main, grid, grid_options);
            main.viewport.retry_pipelines();
            step = Progress;
        } else if (step == Progress && main.host.scene_image_id > before) {
            before = main.host.scene_image_id;
            if (!peer->renderer->mesh_lods().paging.resident) {
                require(++progress_frames < 8, "Failed viewport suppressed main geometry after streaming capacity returned");
                return true;
            }
            if (detached.host.submission <= prior_submission) {
                return true;
            }
            EXPECT_EQ(memory.residency.denied[shadows], denied + 1);
            EXPECT_EQ(target->pipelines, renderer::PipelinePreparation::State::Failed);
            EXPECT_EQ(peer->renderer->mesh_lods().paging.resident, 1U);
            device.set_residency_policy({});
            detached.viewport.retry_pipelines();
            step = Retry;
        } else if (step == Retry && main.host.scene_image_id > before && target->renderer->local_shadow_pages().resident_pages &&
                   target->renderer->material_mips().resident_mip == 0) {
            EXPECT_EQ(target->pipelines, renderer::PipelinePreparation::State::Ready);
            EXPECT_EQ(target->renderer->material_mips().streamed, 1U);
            require(detached.host.scene_image_id != 0, "Retry must present the recovered image");
            // Resize must keep the last image bound when the new pair is denied.
            before = detached.host.last_presented_image_id;
            prior_submission = detached.host.submission;
            original_width = target->renderer->preview_texture().width;
            auto policy = memory.residency.policy;
            policy.budgets[frames].hard_bytes = memory.subsystems[frames].allocated_bytes;
            device.set_residency_policy(policy);
            denied = memory.residency.denied[frames];
            auto bounds = detached.host.window.bounds().value();
            bounds.width -= 97;
            detached.host.window.restore_bounds(bounds);
            step = Resize;
        } else if (step == Resize && memory.residency.denied[frames] > denied && detached.host.submission > prior_submission) {
            EXPECT_EQ(target->pipelines, renderer::PipelinePreparation::State::Failed);
            EXPECT_EQ(detached.host.last_presented_image_id, before);
            EXPECT_EQ(target->renderer->preview_texture().width, original_width);
            device.set_residency_policy({});
            detached.viewport.retry_pipelines();
            step = Recover;
        } else if (step == Recover && detached.host.last_presented_image_id > before) {
            EXPECT_NE(target->renderer->preview_texture().width, original_width);
            EXPECT_EQ(target->pipelines, renderer::PipelinePreparation::State::Ready);
            step = Done;
            return false;
        }
        return true;
    });
    EXPECT_EQ(step, Done);
}
} // namespace
