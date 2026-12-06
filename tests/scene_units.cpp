#include "engine/scene/evaluated_world.h"
#include "engine/scene/native_project.h"
#include "engine/scene/project_authoring.h"
#include "engine/scene/units.h"

#include <cmath>
#include <format>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs::scene;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Test> void require_rejection(Test test, const char* message) {
    try {
        test();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error(message);
}

void check_distance_units() {
    require(parse_distance_meters(" 25 mm") == 0.025f, "Millimeters convert to meters.");
    require(parse_distance_meters("-17.5cm") == -0.175f, "Signed centimeters convert to meters.");
    require(parse_distance_meters("+2.1 km ") == 2100, "Kilometers convert to meters.");
    require(parse_distance_meters("1.25e2 mm") == 0.125f, "Scientific notation supports a suffix.");
    require(parse_distance_meters("3.5") == 3.5f, "Bare distances are in meters.");
    require(format_distance_meters(0.004f) == L"4 mm" && format_distance_meters(-0.125f) == L"-12.5 cm" &&
                format_distance_meters(3.25f) == L"3.25 m" && format_distance_meters(2400) == L"2.4 km",
            "Distance formatting selects an appropriate SI unit.");
    require(format_distance_meters(0.004f, true) == L"0.004 m" && format_distance_meters(-0.125f, true) == L"-0.125 m" &&
                format_distance_meters(2400, true) == L"2400 m",
            "Fixed meter formatting keeps the same unit at both ends of the scale.");
    for (const auto invalid : {"12 px", "1 m/s", "nan m", "1e100 km", "1e-49 mm", "+-1 m", ""}) {
        require_rejection([&] { static_cast<void>(parse_distance_meters(invalid)); }, "Malformed distance was accepted.");
    }
}

void write_fixture(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream target(path, std::ios::binary | std::ios::trunc);
    target << contents;
    target.close();
    require(static_cast<bool>(target), "Could not write the scene-unit fixture.");
}

float depth_at(const Camera& camera, float distance) {
    using namespace DirectX;
    const auto position = XMVector4Transform(XMVectorSet(0, 0, distance, 1), camera.projection(16.0f / 9.0f));
    return XMVectorGetZ(position) / XMVectorGetW(position);
}

void check_projection(const Camera& camera) {
    require(std::abs(depth_at(camera, camera.near_distance_m)) < 0.0001f, "The near clip maps to depth zero.");
    require(std::abs(depth_at(camera, camera.far_distance_m) - 1.0f) < 0.0001f, "The far clip maps to depth one.");
}

void check_import_framing(const std::filesystem::path& folder, float scale) {
    const auto  path = folder / "framing.gltf";
    std::string asset = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AACAvwAAgL8AAAAAAACAPwAAgL8AAAAAAAAAAAAAgD8AAAAA"}],
"bufferViews":[{"buffer":0,"byteLength":36,"target":34962}],
"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-1,-1,0],"max":[1,1,0]}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
"nodes":[{"mesh":0,"scale":[)";
    asset += std::format("{0},{0},{0}", scale);
    asset += "]}]}";
    write_fixture(path, asset);

    using namespace DirectX;
    const auto level = open_level(path);
    const auto camera = evaluate_scene_camera(level.document);
    const auto distance = XMVectorGetX(XMVector3Length(XMLoadFloat3(&camera.position)));
    require(distance > 3 * scale && distance < 4 * scale, "The imported camera fit scales with the geometry.");
    require(camera.near_distance_m < distance && camera.far_distance_m > distance, "The camera clip interval spans the framed geometry.");
    if (scale < 0.01f) {
        require(camera.near_distance_m < 0.001f && camera.far_distance_m < 0.05f, "Millimeter-scale imports receive small clip planes.");
    } else if (scale > 100) {
        require(camera.far_distance_m > 1000, "Kilometer-scale imports receive a large far clip.");
    } else {
        require(camera.near_distance_m == Camera::near_clip && camera.far_distance_m == Camera::far_clip,
                "Ordinary imports retain the legacy clip interval.");
    }
    check_projection(camera);
}

void check_scene_units(const std::filesystem::path& folder) {
    std::filesystem::create_directories(folder);
    Camera camera;
    camera.position = {0, 0, -0.00011f};
    camera.near_distance_m = 0.0001f;
    camera.far_distance_m = 0.0001015f;
    auto  document = create_default_level(camera);
    auto& sun = authored_sun(document)->properties;
    sun.intensity = 100000;
    sun.color = {2, 4, 1};
    SceneObject point;
    point.id = allocate_entity_id(document);
    point.components.light.emplace();
    point.components.light->properties.intensity = 0.25f;
    point.components.light->properties.range = 0.003f;
    document.objects.push_back(point);
    RenderSettings settings;
    settings.exposure_ev = -17;
    settings.ao_radius = 0.0001f;
    settings.reflection_range = 0.001f;
    settings.diffuse_probes = true;
    settings.probe_spacing = 0.4f;
    settings.probe_radius = 20;
    settings.probe_strength = 1.5f;
    set_level_render_settings(document, settings);
    check_projection(camera);

    auto kilometers = camera;
    kilometers.near_distance_m = 10;
    kilometers.far_distance_m = 25000;
    check_projection(kilometers);
    kilometers.far_distance_m = kilometers.near_distance_m;
    require_rejection([&] { validate_camera_clip(kilometers); }, "An empty camera clipping interval must fail.");

    const auto serialized = encode_native_level({tajs::assets::new_asset_id(), "Metric", 1, document});
    const auto reopened = decode_native_level(serialized);
    const auto evaluated = evaluate_world(reopened.document, {});
    require(evaluated.sun.illuminance == 100000 && evaluated.camera.near_distance_m == camera.near_distance_m &&
                evaluated.camera.far_distance_m == camera.far_distance_m,
            "Reopening preserves lux and camera clip distances.");
    require(evaluated.local_lights.size() == 1 && evaluated.local_lights.front().properties.intensity == 0.25f &&
                evaluated.local_lights.front().properties.range == 0.003f,
            "Local lights preserve candela and meter values.");
    require(reopened.document.render_settings == document.render_settings, "Reopening preserves SI renderer settings.");

    for (const float scale : {0.001f, 1.0f, 1000.0f}) {
        check_import_framing(folder, scale);
    }
}
void check_project_settings(const std::filesystem::path& folder) {
    const auto project_folder = folder / tajs::assets::asset_id_string(tajs::assets::new_asset_id());
    const auto path = project_folder / "Settings.tproject";
    create_native_project(path, "Settings fixture");
    NativeProject project(path);
    NativeProject stale(path);
    const auto    level_path = project.startup_level();
    const auto    before = project.read_level(level_path);
    auto          settings = project.descriptor().render_settings;
    edit_render_setting(settings.defaults, "ao_radius_m", "125 cm");
    edit_render_setting(settings.profiles["Preview"], "ao_radius_m", "75 cm");
    settings.selected_profile = "Preview";
    auto                              write = project.settings_write(settings);
    auto                              accepted = settings;
    const tajs::assets::AssetDatabase empty;
    auto                              revisions = project_asset_revisions(project);
    write_project_changes(project, empty, empty, revisions, std::span(&write, 1));
    project.accept_settings_write(std::move(accepted), std::move(write.contents));

    const auto inherited = project.read_level(level_path);
    require(inherited.level.document.render_settings.ao_radius == 0.75f && inherited.level.document.render_overrides.none() &&
                before.contents == inherited.contents,
            "A quality profile updates an inherited value without rewriting the Level.");

    auto stale_write = stale.settings_write({});
    require_rejection([&] { write_project_changes(stale, empty, empty, revisions, std::span(&stale_write, 1)); },
                      "A stale project settings writer must not overwrite the newer descriptor.");
    NativeProject reopened(path);
    require(reopened.descriptor().render_settings == settings, "The project settings survive reopening.");

    auto draft = inherited.level.document;
    require(edit_level_render_setting(draft, settings, "ao_radius_m", "75 cm") && draft.render_overrides.any(),
            "Pinning an inherited value must author an override even when the effective value is unchanged.");
    edit_render_setting(settings.profiles["Preview"], "ao_radius_m", "250 cm");
    inherit_level_render_settings(draft, settings);
    require(draft.render_settings.ao_radius == 0.75f, "A Level override wins over the changed profile.");
    edit_level_render_setting(draft, settings, "ao_radius_m", std::nullopt);
    require(draft.render_overrides.none() && draft.render_settings.ao_radius == 2.5f,
            "Reset clears the Level override and reveals the current profile value.");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        require(argc == 2, "Pass the scene-unit fixture directory.");
        check_distance_units();
        check_scene_units(argv[1]);
        check_project_settings(argv[1]);
        std::cout << "Level units, illuminance, and camera clipping checks passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
