#include "editor/geometry_lab.h"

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
    bool gpu = false;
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
        viewer.resize(static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
        if (window.take_key(VK_TAB)) {
            selected = (selected + 1U) % names.size();
            publish = reset = true;
        }
        if (window.take_key('V')) {
            output = output == Output::Depth ? Output::SurfaceId : Output::Depth;
            publish = true;
        }
        for (unsigned i = 0; i < renderer::attribute_outputs.size(); ++i) {
            if (window.take_key('1' + i) && window.down(VK_SHIFT)) {
                output = renderer::attribute_outputs[i];
                publish = true;
            }
        }
        if (window.take_key('G')) {
            gpu = !gpu;
            publish = true;
        }
        auto options = renderer::geometry_fixture_options(output);
        if (gpu) {
            options.gpu_geometry = true;
            options.mesh_cluster_culling = true;
            options.mesh_page_budget_kib = 32768U;
            options.static_mesh_lod_error_pixels = .5F;
        }
        if (publish) {
            auto world = scene::geometry_fixture(names[selected]);
            initial = world.camera;
            auto const name = names[selected];
            window.title(L"Geometry fixtures  |  " + std::wstring(name.begin(), name.end()) + L"  |  " +
                         std::wstring(renderer::outputs[static_cast<unsigned>(output)].name) +
                         (gpu ? L"  |  TajsGeometry requested" : L"  |  Source") +
                         L"  |  Tab Next   V Depth/ID   Shift+1–3 Attributes   G Geometry   RMB Look   WASD QE Move   R Reset   Esc Close");
            viewer.set_interactive_world(std::move(world), options);
            publish = false;
        }
        if (window.take_key('R') || reset) {
            camera = initial;
            viewer.camera_moved();
            reset = false;
        }
        auto const mouse = window.take_mouse_delta();
        auto const axis = [&](int positive, int negative) { return float(window.down(positive)) - float(window.down(negative)); };
        auto const speed = dt * (window.down(VK_SHIFT) ? 8.F : 1.F);
        auto const forward = axis('W', 'S'), right = axis('D', 'A'), up = axis('E', 'Q');
        if (mouse.x || mouse.y || forward != 0.F || right != 0.F || up != 0.F) {
            camera.turn(float(mouse.x) * .0035F, -float(mouse.y) * .0035F);
            camera.move(forward * speed, right * speed, up * speed);
            viewer.camera_moved();
        }
        viewer.prepare(camera, options);
        auto const preparation = viewer.poll_pipelines(camera, options);
        if (preparation.state == renderer::PipelinePreparation::State::Failed)
            throw std::runtime_error(std::string(preparation.detail));
        if (preparation.state == renderer::PipelinePreparation::State::Pending) {
            timer.wait_until(now + milliseconds(8));
            continue;
        }
        static_cast<void>(device.begin());
        try {
            viewer.record(camera, options);
            auto const preview = viewer.preview_texture();
            if (!preview.resource)
                throw std::runtime_error("Missing geometry fixture preview.");
            device.copy_to_back_buffer(*surface, *preview.resource);
            device.submit(*surface, true, false);
        } catch (...) {
            if (device.is_recording())
                device.cancel_recording();
            throw;
        }
    }
}
} // namespace tajs::editor
