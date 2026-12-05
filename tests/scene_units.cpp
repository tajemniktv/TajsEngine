#include "engine/scene/document.h"
#include "engine/scene/units.h"

#include <cmath>
#include <format>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs::scene;

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Test>
void require_rejection(Test test, const char *message) {
    try {
        test();
    } catch (const std::runtime_error &) {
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
    require(format_distance_meters(0.004f, true) == L"0.004 m" &&
            format_distance_meters(-0.125f, true) == L"-0.125 m" &&
            format_distance_meters(2400, true) == L"2400 m",
            "Fixed meter formatting keeps the same unit at both ends of the scale.");
    for (const auto invalid : {"12 px", "1 m/s", "nan m", "1e100 km", "1e-49 mm", "+-1 m", ""}) {
        require_rejection([&] { static_cast<void>(parse_distance_meters(invalid)); }, "Malformed distance was accepted.");
    }
}

void write_fixture(const std::filesystem::path &path, std::string_view contents) {
    std::ofstream target(path, std::ios::binary | std::ios::trunc);
    target << contents;
    target.close();
    require(static_cast<bool>(target), "Could not write the scene-unit fixture.");
}

void check_project_catalog(const std::filesystem::path &folder) {
    const auto root = std::filesystem::absolute(folder).lexically_normal();
    const auto manifest = root / "catalog.tajsproject";
    const auto startup = root / "startup scene.scene";
    const auto imported = root / "Art" / "sample mesh.glb";
    write_fixture(manifest, "tajs_project 4\nname \"Empty project\"\nstartup_scene \"startup scene.scene\"\n");
    const auto empty = read_project(manifest);
    require(empty.startup_scene == startup && empty.scenes == std::vector{startup} && empty.native_database.empty(),
            "A project without an asset database uses its startup scene as the first catalog entry.");

    const Project project{"Native Lab", startup, {imported, startup}};
    {
        std::ofstream target(manifest, std::ios::binary | std::ios::trunc);
        write_project(target, project, manifest);
        target.close();
        require(static_cast<bool>(target), "Could not write the project catalog fixture.");
    }
    const auto reopened = read_project(manifest);
    require(reopened.name == project.name && reopened.startup_scene == project.startup_scene && reopened.scenes == project.scenes,
            "Project catalog order, relative source paths and startup scene survive a save and reopen.");

    write_fixture(manifest, "tajs_project 4\nstartup_scene \"startup scene.scene\"\nscene \"Art/sample mesh.glb\"\n");
    require(read_project(manifest).scenes == std::vector{startup, imported},
            "The startup scene is available even when omitted from the explicit catalog.");
    write_fixture(manifest, "tajs_project 4\nstartup_scene \"startup scene.scene\"\nscene \"Art/sample mesh.glb\"\n"
                            "scene \"Art/../Art/sample mesh.glb\"\n");
    require_rejection([&] { static_cast<void>(read_project(manifest)); }, "Duplicate project scenes must be rejected.");
}

float depth_at(const Camera &camera, float distance) {
    using namespace DirectX;
    const auto position = XMVector4Transform(XMVectorSet(0, 0, distance, 1), camera.projection(16.0f / 9.0f));
    return XMVectorGetZ(position) / XMVectorGetW(position);
}

void check_projection(const Camera &camera) {
    require(std::abs(depth_at(camera, camera.near_distance_m)) < 0.0001f, "The near clip maps to depth zero.");
    require(std::abs(depth_at(camera, camera.far_distance_m) - 1.0f) < 0.0001f, "The far clip maps to depth one.");
}

void check_import_framing(const std::filesystem::path &folder, float scale) {
    const auto path = folder / "framing.gltf";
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
    const auto scene = read_scene(path);
    const auto &camera = scene.camera;
    const auto distance = XMVectorGetX(XMVector3Length(XMLoadFloat3(&camera.position)));
    require(distance > 3 * scale && distance < 4 * scale, "The imported camera fit scales with the geometry.");
    require(camera.near_distance_m < distance && camera.far_distance_m > distance,
            "The camera clip interval spans the framed geometry.");
    if (scale < 0.01f) {
        require(camera.near_distance_m < 0.001f && camera.far_distance_m < 0.05f,
                "Millimeter-scale imports receive small clip planes.");
    } else if (scale > 100) {
        require(camera.far_distance_m > 1000, "Kilometer-scale imports receive a large far clip.");
    } else {
        require(camera.near_distance_m == Camera::near_clip && camera.far_distance_m == Camera::far_clip,
                "Ordinary imports retain the legacy clip interval.");
    }
    check_projection(camera);
}

void check_scene_units(const std::filesystem::path &folder) {
    std::filesystem::create_directories(folder);
    const auto legacy = folder / "legacy-light.scene";
    write_fixture(legacy, "camera 0 0 -9 0 0 0\nlight 0 1 0 intensity 3 color 2 4 1\n");
    auto document = read_scene(legacy);
    require(std::abs(document.directional_intensity - 3 * rec709_luminance({2, 4, 1})) < 0.00001f,
            "A legacy multiplier converts its old RGB radiance to lux.");
    require(document.camera.near_distance_m == Camera::near_clip && document.camera.far_distance_m == Camera::far_clip,
            "A legacy camera keeps its default clip planes.");
    check_projection(document.camera);

    const auto canonical = folder / "metric-light.scene";
    write_fixture(canonical, "camera 0 0 -0.00011 0 0 -0.0001 clip 0.0001 0.0001015\n"
                             "light 0 1 0 illuminance 100000 color 2 4 1\n"
                             "point_light 0 0 0 1 1 1 0.25 0.003 id 5\n"
                             "render exposure_ev -17 ao_radius 0.0001 reflection_range 0.001 "
                             "diffuse_probes true probe_spacing 0.4 probe_radius 20 probe_strength 1.5\n");
    document = read_scene(canonical);
    require(document.directional_intensity == 100000, "Canonical illuminance is independent of RGB magnitude.");
    require(document.objects.front().light.intensity == 0.25f &&
            document.objects.front().light.range == 0.003f, "Local lights preserve candela and meter values.");
    check_projection(document.camera);

    auto kilometers = document.camera;
    kilometers.near_distance_m = 10;
    kilometers.far_distance_m = 25000;
    check_projection(kilometers);
    kilometers.far_distance_m = kilometers.near_distance_m;
    require_rejection([&] { validate_camera_clip(kilometers); }, "An empty camera clipping interval must fail.");

    const auto roundtrip = folder / "metric-roundtrip.scene";
    {
        std::ofstream target(roundtrip, std::ios::binary | std::ios::trunc);
        write_scene(target, document, roundtrip);
        target.close();
        require(static_cast<bool>(target), "Could not save the metric scene fixture.");
    }
    const auto reopened = read_scene(roundtrip);
    require(reopened.directional_intensity == document.directional_intensity &&
            reopened.camera.near_distance_m == document.camera.near_distance_m &&
            reopened.camera.far_distance_m == document.camera.far_distance_m,
            "Reopening preserves lux and camera clip distances.");
    require(reopened.render_settings == document.render_settings, "Reopening preserves SI renderer settings.");

    write_fixture(legacy, "camera 0 0 -9 0 0 0\nlight 0 1 0 color 0 0 0\n");
    require(read_scene(legacy).directional_intensity == 0, "A black legacy light remains off.");
    for (const float scale : {0.001f, 1.0f, 1000.0f}) {
        check_import_framing(folder, scale);
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2, "Pass the scene-unit fixture directory.");
        check_distance_units();
        check_scene_units(argv[1]);
        check_project_catalog(argv[1]);
        std::cout << "Scene units, lux compatibility, camera clipping, and project catalog checks passed.\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
