#include "engine/renderer/frame/renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using namespace DirectX;

constexpr unsigned width = 128;
constexpr unsigned height = 96;
constexpr scene::EntityId visible_id = 0xFEDC1234'83AB0012ull;
constexpr scene::EntityId other_id = 0x12345678'83AB0012ull;

void require(bool result, const char *message) {
    if (!result) {
        throw std::runtime_error(message);
    }
}

struct Projection {
    float x;
    float y;
    float depth;
};

Projection project(XMFLOAT3 position, const scene::Camera &camera,
                   unsigned viewport_width = width, unsigned viewport_height = height) {
    const auto matrix = camera.view() * camera.projection(static_cast<float>(viewport_width) / viewport_height);
    XMFLOAT4 clip{};
    XMStoreFloat4(&clip, XMVector4Transform(XMVectorSet(position.x, position.y, position.z, 1.0f), matrix));
    return {0.5f + 0.5f * clip.x / clip.w, 0.5f - 0.5f * clip.y / clip.w, clip.z / clip.w};
}

std::size_t pixel(Projection position, unsigned viewport_width = width, unsigned viewport_height = height) {
    return static_cast<unsigned>(position.y * viewport_height) * viewport_width +
           static_cast<unsigned>(position.x * viewport_width);
}

std::array<float, 4> sample(const platform::LinearImage &image, std::size_t pixel_index) {
    const auto *value = image.pixels.data() + 4 * pixel_index;
    return {value[0], value[1], value[2], value[3]};
}

void check_motion(std::array<float, 4> value, float x, float y, float depth) {
    require(value[3] == 1.0f && std::abs(value[0] - x) < 0.0001f &&
                std::abs(value[1] - y) < 0.0001f && std::abs(value[2] - depth) < 0.0001f,
            "Surface motion must match the previous camera and object projection of the same raster point.");
}

void run(const std::filesystem::path &assets, bool warp, bool validate) {
    graphics::Device device(nullptr, warp, validate);
    renderer::Renderer viewer(device, assets);
    viewer.resize(width, height);
    scene::SceneDocument document;
    document.camera.position = {0, 0, -6};
    document.directional_intensity = 0;
    scene::SceneObject offscreen;
    offscreen.id = 81;
    offscreen.position = {50, 0, 0};
    scene::SceneObject box;
    box.id = visible_id;
    box.position = {-0.9f, 0, 0};
    scene::SceneObject other = box;
    other.id = other_id;
    other.position.x = 1.5f;
    // The two visible rows compact past the off-screen row. The visible IDs share their low 32 bits.
    document.objects = {offscreen, box, other};
    viewer.set_scene(document, false);

    renderer::FrameOptions frame;
    frame.output = renderer::Output::SurfaceId;
    const auto render = [&] { viewer.draw(document.camera, frame); };
    const XMFLOAT3 front{box.position.x, box.position.y, -0.5f * box.size.z};
    const XMFLOAT3 other_front{other.position.x, other.position.y, -0.5f * other.size.z};
    const auto box_initial = project(front, document.camera);
    const auto other_initial = project(other_front, document.camera);
    render();
    auto ids = viewer.capture_surface_ids();
    require(ids.width == width && ids.height == height && ids.pixels.size() == width * height,
            "Surface ID capture must retain the viewport extent.");
    require(ids.pixels.front() == 0 && ids.pixels[pixel(box_initial)] == visible_id &&
                ids.pixels[pixel(other_initial)] == other_id &&
                std::ranges::find(ids.pixels, offscreen.id) == ids.pixels.end(),
            "Surface IDs must preserve both words and follow the original row through culling.");
    const auto ids_preview = viewer.capture();
    require(ids_preview[0] == 0 && ids_preview[1] == 0 && ids_preview[2] == 0 &&
                ids_preview[4 * pixel(box_initial)] > 0,
            "Surface ID preview should color covered IDs and keep the background black.");
    require(sample(viewer.capture_linear(renderer::Output::MotionVectors), pixel(box_initial))[3] == 0.0f,
            "A first raster frame has no previous correspondence.");

    frame.output = renderer::Output::MotionVectors;
    render();
    check_motion(sample(viewer.capture_linear(frame.output), pixel(box_initial)), 0, 0, box_initial.depth);
    const auto still_preview = viewer.capture();
    require(still_preview[4 * pixel(box_initial)] >= 127 && still_preview[4 * pixel(box_initial)] <= 128,
            "Motion preview should show a stationary covered surface at the center of its signed range.");

    document.objects[1].position.x += 0.11f;
    viewer.set_scene(document, false);
    document.objects[1].position.x += 0.29f;
    viewer.set_scene(document, false);
    const XMFLOAT3 moved_front{front.x + 0.4f, front.y, front.z};
    const auto moved = project(moved_front, document.camera);
    render();
    const auto raster_move = viewer.capture_linear(frame.output);
    check_motion(sample(raster_move, pixel(moved)), box_initial.x - moved.x, 0, box_initial.depth);
    check_motion(sample(raster_move, pixel(other_initial)), 0, 0, other_initial.depth);

    document.camera.position.x += 0.25f;
    const auto camera_move = project(moved_front, document.camera);
    render();
    check_motion(sample(viewer.capture_linear(frame.output), pixel(camera_move)), moved.x - camera_move.x, 0, moved.depth);

    const auto culled = viewer.capture_surface_ids().pixels;
    frame.gpu_frustum_culling = false;
    render();
    require(viewer.capture_surface_ids().pixels == culled, "Direct and compacted raster IDs must agree exactly.");
    check_motion(sample(viewer.capture_linear(frame.output), pixel(camera_move)), 0, 0, camera_move.depth);

    // An ID removed between draws has no correspondence when restored, even at identical coordinates.
    const auto restored = document.objects[1];
    document.objects.erase(document.objects.begin() + 1);
    viewer.set_scene(document, false);
    document.objects.insert(document.objects.begin() + 1, restored);
    viewer.set_scene(document, false);
    render();
    require(viewer.capture_surface_ids().pixels[pixel(camera_move)] == visible_id &&
                sample(viewer.capture_linear(frame.output), pixel(camera_move))[3] == 0,
            "A removed and reinserted ID must not inherit the earlier transform.");
    render();
    check_motion(sample(viewer.capture_linear(frame.output), pixel(camera_move)), 0, 0, camera_move.depth);

    viewer.reset_surface_history();
    render();
    require(sample(viewer.capture_linear(frame.output), pixel(camera_move))[3] == 0,
            "Explicit scene replacement must clear motion correspondence.");
    viewer.resize(96, 80);
    render();
    const auto resized = viewer.capture_linear(frame.output);
    require(resized.width == 96 && resized.height == 80 &&
                sample(resized, pixel(project(moved_front, document.camera, 96, 80), 96, 80))[3] == 0,
            "Resize must reset motion and publish the new viewport extent.");

    frame.output = renderer::Output::Lighting;
    frame.temporal_antialiasing = true;
    constexpr unsigned resized_width = 96, resized_height = 80;
    // Two queued temporal frames use Halton (0.5, 1/3) then (0.25, 2/3). Motion includes both jitters.
    viewer.draw(document.camera, frame, renderer::FrameDestination::Window);
    viewer.draw(document.camera, frame, renderer::FrameDestination::Window);
    const auto jittered = project(moved_front, document.camera, resized_width, resized_height);
    check_motion(sample(viewer.capture_linear(renderer::Output::MotionVectors), pixel(jittered, resized_width, resized_height)),
                 0.25f / resized_width, (1.0f / 3.0f) / resized_height, jittered.depth);
    frame.temporal_antialiasing = false;

    auto cutout = scene::read_scene(assets / "textured.gltf");
    viewer.resize(width, height);
    viewer.reset_surface_history();
    frame.output = renderer::Output::SurfaceId;
    viewer.set_scene(cutout, false);
    viewer.draw(cutout.camera, frame);
    auto masked = viewer.capture_surface_ids();
    cutout.objects.front().material.alpha_cutoff = 0;
    viewer.set_scene(cutout, false);
    viewer.draw(cutout.camera, frame);
    const auto opaque = viewer.capture_surface_ids();
    bool saw_hole = false;
    for (std::size_t i = 0; i < opaque.pixels.size(); ++i) {
        saw_hole |= masked.pixels[i] == 0 && opaque.pixels[i] == cutout.objects.front().id;
    }
    require(saw_hole, "Alpha-masked pixels must leave the raw surface ID cleared.");

    scene::SceneDocument hierarchy;
    hierarchy.camera.position = {0, 0, -6};
    scene::SceneObject child;
    child.id = 10;
    child.parent = 11;
    scene::SceneObject group;
    group.id = 11;
    group.shape = scene::Shape::Group;
    group.position.x = -0.4f;
    hierarchy.objects = {child, group};

    viewer.reset_surface_history();
    frame.output = renderer::Output::MotionVectors;
    viewer.set_scene(hierarchy, true);
    viewer.draw(hierarchy.camera, frame, renderer::FrameDestination::Window);
    const auto before_group_move = project({-0.4f, 0, -0.5f}, hierarchy.camera);
    hierarchy.objects[1].position.x = 0.6f;
    const auto publication = viewer.set_scene(hierarchy, true);
    require(publication.ray_tlas_refitted && !publication.ray_blas_uploaded,
            "Moving a group must refit the child's world-space TLAS placement and retain mesh BLAS data.");
    viewer.draw(hierarchy.camera, frame, renderer::FrameDestination::Window);
    const auto after_group_move = project({0.6f, 0, -0.5f}, hierarchy.camera);
    const auto location = pixel(after_group_move);
    require(viewer.capture_surface_ids().pixels[location] == child.id,
            "A group transform must move its child without replacing the child's surface ID.");
    check_motion(sample(viewer.capture_linear(frame.output), location),
                 before_group_move.x - after_group_move.x, 0, before_group_move.depth);

    scene::remove_entity(hierarchy, group.id);
    viewer.set_scene(hierarchy, true);
    viewer.draw(hierarchy.camera, frame);
    require(viewer.capture_surface_ids().pixels[location] == child.id,
            "Removing the group should preserve the child's world position and surface identity.");
    check_motion(sample(viewer.capture_linear(frame.output), location), 0, 0, after_group_move.depth);
}

} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true, validate = false;
        for (int i = 2; i < argc; ++i) {
            const std::wstring_view option = argv[i];
            if (option == L"--hardware") {
                warp = false;
            } else if (option == L"--validate") {
                validate = true;
            } else {
                throw std::invalid_argument("Unknown motion/surface test option.");
            }
        }
        run(argv[1], warp, validate);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
