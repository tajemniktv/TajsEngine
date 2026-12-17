#include "editor/geometry_lab.h"
#include "editor/culling_grid.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/scene/geometry_fixture.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace tajs::editor {
void inspect_geometry_fixtures(platform::Window& owner, std::filesystem::path const& shaders,
                               std::shared_ptr<renderer::RenderResources> const& resources) {
    using namespace std::chrono;
    using renderer::Output;
    bool                       gpu = false, hiz = false;
    bool                       bounds = false, advance = false, paused = false;
    unsigned                   pose = 0;
    scene::RenderWorldSnapshot world;
    // The owner drains editor recording before lending the device. Never stage
    // fixtures in a Scene document or use its persisted camera or settings.
    bool             closed = false;
    platform::Window window(nullptr, owner.handle(), SIZE{1280, 720});
    window.set_quit_on_destroy(false);
    window.set_ui_input({}, [](POINT) { return true; }, {});
    window.set_handler([&](UINT message, WPARAM, LPARAM) -> std::optional<LRESULT> {
        if (message != WM_CLOSE)
            return std::nullopt;
        closed = true;
        return 0;
    });
    auto&                  device = resources->device();
    auto const             surface = device.create_presentation_surface(window.handle());
    renderer::Renderer     viewer(device, shaders, resources);
    auto const&            names = scene::geometry_fixture_names;
    std::size_t            selected = 0;
    auto                   output = Output::SurfaceId;
    scene::Camera          initial, camera;
    bool                   publish = true;
    bool                   reset = true;
    platform::MessageTimer timer;
    auto                   last = steady_clock::now();
    std::wstring           title;
    bool                   request_grid = false, frozen = false;
    SIZE                   frozen_size{}, drawn_size{};
    bool                   redraw = true, overlay_dirty = false;
    auto const show_pose = [&] { window.title(L"Paused pose " + std::to_wstring(pose) + L"  |  N Step   Space Resume  |  " + title); };
    window.show();
    window.focus_scene();
    while (window.poll(true) && !closed && window.handle() && !window.take_key(VK_ESCAPE)) {
        auto const now = steady_clock::now();
        auto const dt = std::min(.05F, duration<float>(now - last).count());
        last = now;
        auto const size = window.client_size();
        window.set_scene_region({0, 0, size.cx, size.cy});
        static_cast<void>(window.take_pointer_events());
        if (!window.presentable() || size.cx <= 0 || size.cy <= 0 ||
            !device.try_resize_surface(*surface, static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy))) {
            timer.wait_until(now + milliseconds(16));
            continue;
        }
        if (window.take_key('C')) {
            if (frozen) {
                frozen = false;
                overlay_dirty = true;
                window.title(title);
            } else
                request_grid = true;
        }
        if (frozen && size.cx == frozen_size.cx && size.cy == frozen_size.cy) {
            static_cast<void>(window.take_mouse_delta());
            timer.wait_until(now + milliseconds(16));
            continue;
        }
        if (frozen) {
            frozen = false;
            window.title(title);
        }
        viewer.resize(static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
        if (window.take_key(VK_TAB)) {
            selected = (selected + 1U) % names.size();
            publish = reset = true;
        }
        if (window.take_key('B')) {
            bounds = !bounds;
            overlay_dirty = true;
        }
        if (window.take_key('M')) {
            output = Output::MotionVectors;
            publish = true;
        }
        auto const animated = scene::animated_geometry_fixture(names[selected]);
        auto const toggle = window.take_key(VK_SPACE);
        auto const step = window.take_key('N');
        if (!animated || reset)
            paused = false;
        else if (step || toggle)
            paused = step || !paused;
        if (window.take_key('V')) {
            output = output == Output::Depth ? Output::SurfaceId : Output::Depth;
            publish = true;
        }
        for (unsigned i = 0; i < renderer::geometry_shortcuts.size(); ++i) {
            if (window.take_key('1' + i, true)) {
                output = renderer::geometry_shortcuts[i];
                publish = true;
            }
        }
        if (window.take_key('G')) {
            gpu = !gpu;
            publish = true;
        }
        if (window.take_key('H')) {
            hiz = !hiz;
            publish = true;
        }
        auto options = renderer::geometry_fixture_options(output);
        if (hiz) {
            options.gpu_occlusion_culling = true;
            // Keep the first-pass argument copy out of ordinary frames.
            options.depth_prediction = request_grid ? renderer::DepthPrediction::Measure : renderer::DepthPrediction::Enabled;
        }
        if (gpu) {
            options.gpu_geometry = true;
            options.mesh_cluster_culling = true;
            options.mesh_page_budget_kib = 32768U;
            options.static_mesh_lod_error_pixels = .5F;
        }
        if (publish) {
            if (reset) {
                world = scene::geometry_fixture(names[selected]);
                pose = 0;
                advance = false;
            }
            initial = world.camera;
            auto const name = names[selected];
            title =
                L"Geometry fixtures  |  " + std::wstring(name.begin(), name.end()) + L"  |  " +
                std::wstring(renderer::outputs[static_cast<unsigned>(output)].name) +
                (gpu ? L"  |  TajsGeometry requested" : L"  |  Source") + (hiz ? L"  |  Hi-Z requested" : L"  |  Frustum") +
                L"  |  H Hi-Z   Tab Next   V Depth/ID   Shift+1–9 Geometry   G GPU   C Culling   M Motion   B Bounds   Space Pause   N Step   RMB Look   WASD QE Move   R Reset   Esc Close";
            window.title(title);
        }
        if (window.take_key('R') || reset) {
            redraw = true;
            camera = initial;
            viewer.camera_moved();
            reset = false;
        }
        auto const mouse = window.take_mouse_delta();
        auto const axis = [&](int positive, int negative) { return float(window.down(positive)) - float(window.down(negative)); };
        auto const speed = dt * (window.down(VK_SHIFT) ? 8.F : 1.F);
        auto const forward = axis('W', 'S'), right = axis('D', 'A'), up = axis('E', 'Q');
        if (mouse.x || mouse.y || forward != 0.F || right != 0.F || up != 0.F) {
            redraw = true;
            camera.turn(float(mouse.x) * .0035F, -float(mouse.y) * .0035F);
            camera.move(forward * speed, right * speed, up * speed);
            viewer.camera_moved();
        }
        if (animated && advance && (!paused || step)) {
            pose = (pose + 1) % scene::geometry_pose_period;
            scene::pose_geometry_fixture(world, pose);
            publish = true;
        }
        if (publish) {
            viewer.set_interactive_world(world, options);
            advance = publish = false;
            redraw = true;
        }
        // Keep the last motion field intact while paused. Re-rendering an
        // unchanged pose would replace it with a stationary history pair.
        bool const hold = paused && !(hiz && request_grid) && !redraw && drawn_size.cx == size.cx && drawn_size.cy == size.cy;
        if (hold && !overlay_dirty && !request_grid) {
            if (toggle)
                show_pose();
            timer.wait_until(now + milliseconds(16));
            continue;
        }
        if (!hold) {
            redraw = true;
            viewer.prepare(camera, options);
            auto const preparation = viewer.poll_pipelines(camera, options);
            if (preparation.state == renderer::PipelinePreparation::State::Failed)
                throw std::runtime_error(std::string(preparation.detail));
            if (preparation.state == renderer::PipelinePreparation::State::Pending) {
                timer.wait_until(now + milliseconds(8));
                continue;
            }
        }
        auto present = [&] {
            auto const preview = viewer.preview_texture();
            if (!preview.resource)
                throw std::runtime_error("Missing geometry fixture preview.");
            device.copy_to_back_buffer(*surface, *preview.resource);
            device.submit(*surface, true, false);
        };
        static_cast<void>(device.begin());
        try {
            if (hold)
                viewer.record_preview_overlay(bounds ? &world.bounds : nullptr);
            else
                viewer.record(camera, options, bounds ? &world.bounds : nullptr);
            present();
            drawn_size = size;
            overlay_dirty = redraw = false;
            advance = true;
            if (paused)
                show_pose();
            else if (toggle)
                window.title(title);
            // Decode once on explicit request. Recompose only the overlay,
            // then hold this exact frame until C or a resize resumes it.
            if (std::exchange(request_grid, false)) {
                if (!viewer.frame_plan().executes(renderer::Stage::Culling)) {
                    window.title(title + L"  |  No culling pass");
                    continue;
                }
                auto const decisions = viewer.capture_culling_decisions();
                auto const panel = culling_overlay(decisions.grid(32), static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
                static_cast<void>(device.begin());
                viewer.record_preview_overlay(bounds ? &world.bounds : nullptr, panel.triangles);
                present();
                frozen = true;
                frozen_size = size;
                auto const         counts = decisions.counts();
                std::wstring const legend =
                    decisions.prediction_measured
                        ? L"  |  Cyan both " + std::to_wstring(counts.repeated) + L", blue recovered " + std::to_wstring(counts.recovered) +
                              L", orange first only " + std::to_wstring(counts.predicted - counts.repeated) + L", gray neither"
                        : std::wstring(hiz ? L"  |  Prediction unavailable" : L"") + L"  |  Green submitted, gray omitted";
                window.title(L"Culling snapshot  |  " + std::to_wstring(counts.final_visible) + L" submitted of " +
                             std::to_wstring(panel.total) + L" candidates  |  Showing first " + std::to_wstring(panel.shown) + legend +
                             L"  |  C Resume   Esc Close");
            }
        } catch (...) {
            if (device.is_recording())
                device.cancel_recording();
            throw;
        }
    }
}
} // namespace tajs::editor
