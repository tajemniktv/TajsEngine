#pragma once

#include "tests/support/lighting_route.h"

#include "engine/assets/native_import.h"
#include "engine/assets/pbrt.h"
#include "engine/scene/geometry_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string_view>
#include <vector>

namespace tajs::test::benchmark {
inline constexpr std::array<std::string_view, 41> names{"empty",
                                                        "direct-1080",
                                                        "direct-split",
                                                        "unlit",
                                                        "pbr",
                                                        "geometry",
                                                        "coverage",
                                                        "textured",
                                                        "layered",
                                                        "directional",
                                                        "directional-diffuse",
                                                        "directional-specular",
                                                        "point",
                                                        "spot",
                                                        "point-cluster",
                                                        "many-spread",
                                                        "many-overlap",
                                                        "shadow-static",
                                                        "shadow-moving",
                                                        "cornell",
                                                        "material",
                                                        "energy",
                                                        "penumbra",
                                                        "indoor",
                                                        "outdoor",
                                                        "dynamic",
                                                        "streaming",
                                                        "shadow-off",
                                                        "studio",
                                                        "courtyard",
                                                        "point-visibility",
                                                        "directional-depth",
                                                        "geometry-depth",
                                                        "geometry-split-depth",
                                                        "geometry-degenerate-depth",
                                                        "directional-cpu",
                                                        "directional-visibility",
                                                        "directional-software",
                                                        "point-software",
                                                        "many-spread-raster",
                                                        "many-overlap-raster"};
inline constexpr unsigned                         period = 12;

struct Fixture {
    scene::RenderWorldSnapshot world{};
    // Keep the historical forward baseline for the matched visibility and software trials.
    renderer::FrameOptions frame{.opaque_shading = scene::OpaqueShading::ForwardControl};
    std::string_view       name;
    bool                   changing = false;
};

namespace detail {
// A 3.2 x 1.8 metre orthographic film. Subdivide the same triangle without
// changing its silhouette, UVs, draw count or depth complexity.
inline std::shared_ptr<assets::MeshAsset const> triangle(unsigned n, std::string_view name) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-1.6F, -.9F, 0};
    mesh->max = {1.6F, .9F, 0};
    mesh->texcoord_mask = 1;
    for (unsigned y = 0; y <= n; ++y) {
        for (unsigned x = 0; x <= n - y; ++x) {
            float const v = float(y) / float(n);
            float const u = float(x) / float(n) + .5F * v;
            auto const  a = static_cast<unsigned>(mesh->vertices.size());
            mesh->vertices.push_back(
                {.position = {3.2F * u - 1.6F, 1.8F * v - .9F, 0}, .normal = {0, 0, -1}, .uv = {u, v}, .tangent = {1, 0, 0, -1}});
            if (x + y < n) {
                unsigned const b = a + n - y + 1U;
                mesh->indices.insert(mesh->indices.end(), {a, b, a + 1U});
                if (x + y + 1U < n) {
                    mesh->indices.insert(mesh->indices.end(), {a + 1U, b, b + 1U});
                }
            }
        }
    }
    if (name == "geometry-split-depth") {
        // Preserve primitive order and all attributes, with no index reuse.
        auto const vertices = std::move(mesh->vertices);
        mesh->vertices.clear();
        mesh->vertices.reserve(mesh->indices.size());
        for (auto& index : mesh->indices) {
            mesh->vertices.push_back(vertices[index]);
            index = static_cast<unsigned>(mesh->vertices.size() - 1U);
        }
    } else if (name == "geometry-degenerate-depth") {
        // Stress primitive assembly without new coverage or distinct vertices.
        // The driver can reject these before triangle setup.
        for (unsigned i = 0; i < n * n; ++i) {
            mesh->indices.insert(mesh->indices.end(), {0U, 0U, 0U});
        }
    }
    return mesh;
}

inline std::shared_ptr<assets::ImageAsset const> checker(unsigned frequency) {
    // Uncompressed BGRA TGA. The same source bytes exercise native texture
    // decoding, mip creation and filtering at every resolution.
    constexpr unsigned side = 256;
    auto               image = std::make_shared<assets::ImageAsset>();
    auto&              bytes = image->encoded;
    bytes.resize(18 + side * side * 4);
    bytes[2] = 2;
    bytes[13] = bytes[15] = 1;
    bytes[16] = 32;
    bytes[17] = 0x28;
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side; ++x) {
            auto* p = bytes.data() + 18 + 4 * (y * side + x);
            p[0] = p[1] = p[2] = ((x / frequency + y / frequency) % 2U) ? 224 : 64;
            p[3] = 255;
        }
    }
    return image;
}

inline void update_bounds(scene::RenderWorldSnapshot& world) {
    using namespace DirectX;
    if (world.sections.empty()) {
        return;
    }
    world.bounds = test::bounds(world.sections.front());
    for (auto& section : world.sections) {
        section.bounds = test::bounds(section);
        XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&section.bounds.min)));
        XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&section.bounds.max)));
    }
}

inline scene::RenderWorldSnapshot reference_world(std::string_view name) {
    auto const            file = name == "cornell" ? "Cornell.pbrt" : name == "material" ? "Material.pbrt" : "Penumbra.pbrt";
    auto const            path = std::filesystem::path(TAJS_TEST_FIXTURES) / "rendering" / "reference" / file;
    assets::AssetDatabase database;
    auto const            asset = assets::import_model_scene(database, path, assets::load_pbrt(path));
    auto const&           graph = database.find(asset)->get<assets::SceneAsset>()->graph;
    auto                  world = scene::extract_render_world(graph, database);
    require(world.camera_entity && world.environment.strength == 0 && !world.sections.empty(),
            "The PBRT fixture needs its imported camera, zero-strength sky and surfaces.");
    return world;
}

inline void furnace(scene::RenderWorldSnapshot& world) {
    // Unit radiance (RGBE exponent 129, mantissas 128). A Lambertian
    // receiver should return its reflectance independently of incident angle.
    constexpr std::string_view header = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
    auto                       bytes = std::make_shared<std::vector<std::uint8_t>>(header.begin(), header.end());
    bytes->insert(bytes->end(), {128, 128, 128, 129, 128, 128, 128, 129});
    world.environment.encoded = bytes;
    world.environment.strength = 1;
    auto& patch = world.sections.emplace_back(test::section(1));
    test::set_scale(patch, {4, 3, .1F});
    patch.material.base_color = {1, .5F, .25F};
    patch.material.specular_factor = 0;
}

inline void direct_fixture(Fixture& fixture) {
    auto const name = fixture.name;
    auto&      world = fixture.world;
    auto&      frame = fixture.frame;
    if (name == "empty") {
        return;
    }
    auto& receiver = world.sections.emplace_back(test::section(1));
    receiver.mesh = triangle(name.starts_with("geometry") ? 64U : 1U, name);
    receiver.material.unlit = name == "unlit";
    frame.direct_diffuse = name != "directional-specular";
    frame.direct_specular = name != "directional-diffuse";
    if (name == "unlit" || name == "pbr") {
        return;
    }
    if (name == "coverage") {
        test::set_scale(receiver, {.5F, .5F, 1});
    }
    if (name == "textured" || name == "layered") {
        receiver.material.base_color_texture.image = checker(16);
        if (name == "layered") {
            auto& layer = receiver.material.masked_layer.emplace();
            layer.mask.image = checker(32);
            layer.color = {.75F, .35F, .06F};
            layer.roughness = .24F;
            layer.metallic = .85F;
        }
    }

    bool const many = name.starts_with("many-");
    bool const clustered = name == "point-cluster" || name == "many-spread" || name == "many-overlap";
    if (name.ends_with("-depth")) {
        frame.gpu_occlusion_culling = true;
    } else if (name == "directional-cpu") {
        frame.gpu_frustum_culling = false;
    } else if (name.ends_with("-software")) {
        frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    } else if (name.ends_with("-visibility") || clustered) {
        frame.opaque_shading = scene::OpaqueShading::VisibilityBuffer;
        if (clustered) {
            frame.light_trial = renderer::AnalyticLightTrial::ReceiverClusters;
        }
    }
    bool const local = many || name.starts_with("point") || name == "spot";
    if (local) {
        for (unsigned i = 0; i < (many ? 32U : 1U); ++i) {
            auto& light = world.lights.emplace_back();
            light.entity = i + 10U;
            light.kind = name == "spot" ? scene::LightKind::Spot : scene::LightKind::Point;
            light.properties.shadows = false;
            if (many) {
                // Equal ranges, powers and depth. Compress only the lateral spread
                // to force the tile overflow path alongside sparse receivers.
                float const spacing = name.starts_with("many-overlap") ? .04F : .36F;
                light.position = {spacing * (float(i % 8) - 3.5F), spacing * (float(i / 8) - 1.5F), -.25F};
                light.properties.intensity = .05F;
                light.properties.range = .54F;
            } else {
                light.position = {0, 0, -2};
                light.properties.intensity = 20;
                light.properties.range = 10;
            }
        }
        return;
    }
    auto& sun = world.lights.emplace_back();
    sun.entity = 10;
    sun.kind = scene::LightKind::Directional;
    sun.properties.direction = {0, 0, -1};
    sun.properties.intensity = 5;
    sun.properties.shadows = name == "shadow-static" || name == "shadow-moving";
    if (sun.properties.shadows || name == "shadow-off") {
        sun.properties.shadows = true;
        if (name != "shadow-off")
            frame.technique = renderer::Technique::Hard;
        sun.properties.direction = {-.6F, 0, -.8F};
        auto& caster = world.sections.emplace_back(test::section(2));
        test::set_scale(caster, {.24F, .45F, .15F});
        test::set_translation(caster, {-.45F, -.2F, -.6F});
    }
}
} // namespace detail

inline void pose(Fixture& fixture, unsigned index) {
    if (!fixture.changing) {
        return;
    }
    auto& world = fixture.world;
    index %= period;
    if (fixture.name == "geo-occlusion-route") {
        // Orbit the first rear layer. Hold both reveals and the closed view
        // to separate disocclusion from prediction on the following frame.
        constexpr std::array<float, period> yaw{0, .28F, .55F, .55F, .28F, 0, 0, -.28F, -.55F, -.55F, -.28F, 0};
        auto&                               camera = world.camera;
        camera.yaw = yaw[index];
        camera.position = {-7.F * std::sin(camera.yaw), 0, 5.F - 7.F * std::cos(camera.yaw)};
        return;
    }
    if (fixture.name == "geo-grid-motion") {
        constexpr std::array<float, period> offsets{0, .05F, .1F, .15F, .1F, .05F, 0, -.05F, -.1F, -.15F, -.1F, -.05F};
        for (auto i : world.animation_layout->dynamic_sections) {
            auto& row = world.sections.at(i);
            row.transform._43 = offsets[index];
            row.bounds = test::bounds(row);
        }
        return;
    }
    if (scene::animated_geometry_fixture(fixture.name)) {
        scene::pose_geometry_fixture(world, (index * scene::geometry_pose_period + period / 2) / period);
        return;
    }
    if (fixture.name == "geo-relief") {
        // Cross subtree boundaries in both directions. Hold each pose for
        // a second frame to separate transition work from retained detail.
        constexpr std::array<float, 6> travel{-6.F, -3.F, 0.F, 6.F, 3.F, 0.F};
        world.camera.position.x = travel[index / 2];
        return;
    }
    if (fixture.name == "shadow-moving") {
        constexpr std::array<float, period> offsets{0, .1F, .2F, .3F, .2F, .1F, 0, -.1F, -.2F, -.3F, -.2F, -.1F};
        test::set_translation(world.sections.at(1), {-.45F + offsets[index], -.2F, -.6F});
    } else {
        constexpr std::array<float, 6> yaw{0, .04F, .43F, .46F, .02F, 0};
        if (fixture.name == "dynamic") {
            route::pose(world, false, index / 2);
        } else {
            // Keep the outside world fixed. Only camera visibility drives paging.
            world.camera.position = {2.4F * route::travel[index / 2], 0, -4.5F};
        }
        world.camera.yaw = yaw[index / 2] + .006F * float(index % 2);
    }
    if (fixture.name != "streaming") {
        detail::update_bounds(world);
    }
}

inline std::string_view geometry_name(std::string_view name) {
    if (name.ends_with("-z"))
        name.remove_suffix(2);
    if (name == "geo-grid-motion")
        return "geo-grid-motion";
    if (name == "geo-occlusion-route")
        return "geo-occlusion-route";
    if (name == "geo-relief-route" || name == "geo-relief-route-shared" || name == "geo-relief-route-distinct")
        return "geo-relief";
    auto const found = std::ranges::find(scene::geometry_fixture_names, name);
    return found == scene::geometry_fixture_names.end() ? std::string_view{} : *found;
}

inline Fixture make_fixture(std::string_view name, unsigned instances = 0) {
    if (auto const geometry = geometry_name(name); !geometry.empty()) {
        auto const output = name.ends_with("-z") ? renderer::Output::Depth : renderer::Output::SurfaceId;
        bool const grid_motion = geometry == "geo-grid-motion";
        bool const orbit = geometry == "geo-occlusion-route";
        auto       world =
            grid_motion ? scene::geometry_fixture("geo-grid", 4096) : scene::geometry_fixture(orbit ? "geo-occluded" : geometry, instances);
        if (orbit) {
            require(world.sections.size() >= 2, "Occlusion route requires a rear layer.");
            world.camera.far_distance_m = 16.F;
            for (std::size_t i = 1; i < world.sections.size(); ++i)
                world.sections[i].transform._43 = 5.F + .5F * float(i - 1) / float(world.sections.size() - 1);
            detail::update_bounds(world);
        }
        if (grid_motion) {
            world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{1040, 1041, 3056}});
            world.bounds.min.z -= .15F;
            world.bounds.max.z += .15F;
        }
        // Keep the entire relief route visible and the static rows outside
        // every frustum. Only mesh sharing differs between the two controls.
        if (name.starts_with("geo-relief-route-") && name != "geo-relief-route-z") {
            auto cube = scene::geometry_fixture("geo-cube").sections.front();
            for (unsigned i = 0; i < 512; ++i) {
                auto& row = world.sections.emplace_back(cube);
                row.id = i + 2;
                if (name.starts_with("geo-relief-route-distinct"))
                    row.mesh = std::make_shared<assets::MeshAsset>(*cube.mesh);
                test::set_translation(row, {32.F + 2.F * float(i % 32), 2.F * float(i / 32), 0.F});
                row.bounds = test::bounds(row);
                world.bounds.max.x = std::max(world.bounds.max.x, row.bounds.max.x);
                world.bounds.max.y = std::max(world.bounds.max.y, row.bounds.max.y);
                world.bounds.max.z = std::max(world.bounds.max.z, row.bounds.max.z);
                world.bounds.min.z = std::min(world.bounds.min.z, row.bounds.min.z);
            }
        }
        return {.world = std::move(world),
                .frame = renderer::geometry_fixture_options(output),
                .name = geometry,
                .changing = orbit || grid_motion || name.starts_with("geo-relief-route") || scene::animated_geometry_fixture(geometry)};
    }
    auto const found = std::ranges::find(names, name);
    require(found != names.end(), "Unknown renderer benchmark fixture.");
    Fixture fixture{.name = *found, .changing = name == "shadow-moving" || name == "dynamic" || name == "streaming"};
    auto&   frame = fixture.frame;
    auto&   world = fixture.world;
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 3.2F;
    world.camera.orthographic_height_m = 1.8F;
    if (name == "cornell" || name == "material" || name == "penumbra" || name == "energy") {
        if (name == "energy") {
            detail::furnace(world);
            detail::update_bounds(world);
        } else {
            world = detail::reference_world(name);
        }
        frame.output = renderer::Output::PathReference;
        frame.continuous_reference = true;
        frame.reference_bounces = 8;
        frame.reference_samples_per_frame = 1;
        frame.mesh_light_sampling = name != "energy";
        frame.ambient_occlusion = false;
        return fixture;
    }
    frame.technique = renderer::Technique::Off;
    frame.ambient_occlusion = false;
    frame.environment_lighting = false;
    frame.visible_background = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.transmission = false;
    frame.participating_media = false;
    if (name == "studio" || name == "courtyard") {
        auto level = scene::open_scene(test::lab_level(name == "studio" ? "MaterialStudio.tscene" : "Courtyard.tscene"));
        world = scene::extract_render_world(level.document, level.assets);
        require(world.sections.size() >= 10 && !world.lights.empty(), "Missing authored geometry or illumination.");
        return fixture;
    }
    if (name == "direct-1080" || name == "direct-split" || name == "indoor" || name == "outdoor" || name == "dynamic" ||
        name == "streaming") {
        bool const outside = name == "outdoor" || name == "streaming";
        world = route::make_world(outside);
        route::pose(world, outside, 0);
        auto& sun = world.lights.front().properties.direction;
        DirectX::XMStoreFloat3(&sun, DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&sun)));
        if (name == "direct-1080" || name == "direct-split") {
            frame.opaque_shading = scene::OpaqueShading::VisibilityBuffer;
            frame.technique = renderer::Technique::Hard;
            frame.split_material_trial = name == "direct-split";
            world.sections.front().material.base_color_texture.image = detail::checker(16);
        }
        if (name == "streaming") {
            frame.mesh_cluster_culling = true;
            frame.mesh_page_budget_kib = 16U;
            frame.static_mesh_lod_error_pixels = .002F;
        }
    } else {
        world.environment.strength = 0;
        detail::direct_fixture(fixture);
    }
    detail::update_bounds(world);
    return fixture;
}

inline void verify(Fixture const& fixture, platform::LinearImage const& image) {
    auto const name = fixture.name;
    auto const count = std::size_t(image.width) * image.height;
    require(count && image.pixels.size() == 4U * count, "Missing benchmark RGBA readback.");
    if (name.starts_with("geo-")) {
        bool const  depth = fixture.frame.output == renderer::Output::Depth;
        std::size_t covered = 0;
        auto const& camera = fixture.world.camera;
        // Unit cube at the origin, front face 1.5 m from the camera.
        // Predict its silhouette without using renderer transforms or bounds.
        double const extent = image.height / (3.0 * std::tan(camera.vertical_fov_degrees * std::numbers::pi / 360.0));
        for (std::size_t i = 0; i < count; ++i) {
            auto const* rgb = image.pixels.data() + i * 4U;
            bool const  hit = depth ? rgb[0] < 1 : rgb[0] != 0;
            covered += hit;
            if (depth) {
                require(rgb[0] >= 0 && rgb[0] <= 1 && rgb[1] == rgb[0] && rgb[2] == rgb[0], "Invalid geometry depth.");
                if (hit && (name == "geo-overlap" || name == "geo-occluded")) {
                    auto const nearest = (1.95F - camera.near_distance_m) / (camera.far_distance_m - camera.near_distance_m);
                    require(std::abs(rgb[0] - nearest) < 1.e-5F, "Depth did not select the nearest layer.");
                }
            } else if (!hit) {
                require(rgb[1] == 0 && rgb[2] == 0, "Background contains stale primitive or facing data.");
            } else {
                if (name == "geo-relief" || name == "geo-occluded")
                    require(rgb[0] == 1, "Unexpected surface behind the front mesh.");
                require(rgb[0] >= 1 && rgb[0] <= fixture.world.sections.size() && std::floor(rgb[0]) == rgb[0] && std::isfinite(rgb[1]) &&
                            rgb[1] >= 0 && std::floor(rgb[1]) == rgb[1] && (rgb[2] == 0 || rgb[2] == 1),
                        "Invalid geometry visibility record.");
                if (!fixture.frame.gpu_geometry)
                    require(rgb[1] < fixture.world.sections[std::size_t(rgb[0]) - 1].mesh->indices.size() / 3,
                            "Primitive outside source mesh.");
            }
            if (name == "geo-masked" || name == "geo-cutout") {
                // Pixel centers in eighths of the sheet. Use an integer test
                // independent of interpolation, projection and mesh data.
                auto const eighth = (8U * (i % image.width) + 4U) / image.width;
                bool const front = name == "geo-cutout" ? eighth >= 2 && eighth < 5 : eighth % 4 == 1 || eighth % 4 == 2;
                if (depth) {
                    auto const expected = ((front ? 2.F : 3.F) - camera.near_distance_m) / (camera.far_distance_m - camera.near_distance_m);
                    require(std::abs(rgb[0] - expected) < 1.e-5F, "Masked depth selected the wrong sheet.");
                } else {
                    require(rgb[0] == (front ? 1.F : 2.F), "Masked coverage selected the wrong material.");
                }
            }
            if (name == "geo-mirrored") {
                // Fold both boxes onto positive X. Their near faces span
                // [0.15, 0.95] m and the inner side extends back to 2.25 m.
                double const focal = extent * 1.5;
                double const x = double(i % image.width) + .5 - image.width * .5;
                double const y = std::abs(double(i / image.width) + .5 - image.height * .5);
                double const u = std::abs(x);
                double const edge =
                    std::max({.15 * focal / 2.25 - u, u - .95 * focal / 1.75, y - .6 * focal / 1.75, (y - 4. * u) / std::sqrt(17.)});
                require(std::abs(edge) <= .5 || hit == (edge < 0), "Mirrored box silhouette changed.");
                if (!hit)
                    continue;
                if (depth) {
                    double const z = std::max(1.75, .15 * focal / u);
                    double const expected =
                        (1. - camera.near_distance_m / z) / (1. - double(camera.near_distance_m) / camera.far_distance_m);
                    require(std::abs(rgb[0] - expected) < 1.e-5, "Incorrect mirrored box depth.");
                } else {
                    // The box has inward triangle winding and authored outward normals.
                    // Raw raster front-face parity flips under the negative X scale.
                    require(rgb[0] == (x < 0 ? 1.F : 2.F) && rgb[2] == (x < 0 ? 0.F : 1.F), "Incorrect mirrored identity or winding.");
                }
            }
            if (name == "geo-cube") {
                auto const x = std::abs(double(i % image.width) + .5 - image.width * .5);
                auto const y = std::abs(double(i / image.width) + .5 - image.height * .5);
                auto const edge = std::max(x, y) - extent * .5;
                require(std::abs(edge) <= .5 || hit == (edge < 0), "Unit cube silhouette changed.");
                if (depth && hit) {
                    double const expected =
                        (1. - camera.near_distance_m / 1.5) / (1. - double(camera.near_distance_m) / camera.far_distance_m);
                    require(std::abs(rgb[0] - expected) < 1.e-5, "Incorrect unit cube depth.");
                }
            }
        }
        require(covered > 0, "Empty geometry capture.");
        if (name == "geo-cube" || name == "geo-sphere" || name == "geo-column" || name == "geo-plane" || name == "geo-cylinder" ||
            name == "geo-cone" || name == "geo-capsule") {
            auto const center = std::size_t(image.height / 2) * image.width + image.width / 2;
            auto const value = image.pixels[4 * center];
            require(depth ? value < 1 : value == 1, "Missing center of the engine primitive.");
            if (image.width >= image.height && image.height >= 16) {
                // Even the cone's projected base and sides span more than
                // 5% of a square sensor at the fixture camera distance.
                auto const square = std::size_t(image.height) * image.height;
                require(covered > square / 20 && covered < square * 3 / 4, "Unexpected engine primitive silhouette area.");
            }
        }
        if (name == "geo-partial" && !depth && image.width >= 8 && image.height >= 4 && fixture.world.sections.size() >= 3) {
            auto const middle = std::size_t(image.height / 2) * image.width;
            require(image.pixels[4 * (middle + image.width / 4)] == 1.F &&
                        image.pixels[4 * (middle + 3 * image.width / 4)] == float(fixture.world.sections.size() / 2 + 2),
                    "Incorrect partial occlusion winners.");
        }
        if (name == "geo-occlusion-route" && !depth) {
            auto const center = std::size_t(image.height / 2) * image.width + image.width / 2;
            require(image.pixels[4 * center] == (std::abs(camera.yaw) > .5F ? 2.F : 1.F), "Incorrect occlusion route center winner.");
        }
        if (name == "geo-occluded")
            require(covered == count, "Missing coverage on front box.");
        if (name == "geo-relief" || name == "geo-seam")
            require(covered == count, "Missing coverage on continuous relief.");
        return;
    }
    std::size_t lit = 0, warm = 0;
    float       darkest = 0, brightest = 0;
    for (std::size_t i = 0; i < count; ++i) {
        auto const* rgb = image.pixels.data() + i * 4U;
        require(std::isfinite(rgb[0]) && std::isfinite(rgb[1]) && std::isfinite(rgb[2]) && std::min({rgb[0], rgb[1], rgb[2]}) >= 0,
                "Invalid scene-linear radiance.");
        if (std::max({rgb[0], rgb[1], rgb[2]}) > 0) {
            darkest = lit ? std::min(darkest, rgb[0]) : rgb[0];
            brightest = std::max(brightest, rgb[0]);
            warm += rgb[0] > 1.2F * rgb[2];
            ++lit;
        }
    }
    if (name == "empty" || name == "pbr") {
        require(lit == 0, "No radiance is expected without an emitter, sky or light.");
        return;
    }
    require(lit > 0, "The benchmark produced black output.");
    if (name == "coverage" || name.starts_with("geometry") || name.starts_with("directional") || name.starts_with("point") ||
        name == "unlit" || name == "textured" || name == "layered") {
        // A one-pixel boundary allowance accounts for edge tie breaking.
        auto const expected = name == "coverage" ? .125 : .5;
        require(std::abs(double(lit) - double(count) * expected) <= image.width + image.height, "Triangle screen coverage changed.");
    }
    if (name == "textured") {
        require(brightest > 1.2F * darkest && !warm, "The neutral checker lost contrast or acquired a tint.");
    } else if (name == "layered") {
        require(warm > lit / 4U, "The warm masked overlay disappeared.");
    }
    // Sample interior regions to avoid jittered edges and individual noisy paths.
    auto const region = [&](float x0, float x1, unsigned channel, float y0 = .4F, float y1 = .6F) {
        double   sum = 0;
        unsigned samples = 0;
        for (unsigned y = unsigned(y0 * float(image.height)); y < unsigned(y1 * float(image.height)); ++y) {
            for (unsigned x = unsigned(x0 * float(image.width)); x < unsigned(x1 * float(image.width)); ++x) {
                sum += image.pixels[4U * (std::size_t(y) * image.width + x) + channel];
                ++samples;
            }
        }
        require(samples > 0, "Image too small to evaluate the benchmark region.");
        return sum / samples;
    };
    if (name == "shadow-static" || name == "shadow-moving") {
        // The caster at z=-0.6 casts 0.45 m to its right on z=0. Sample
        // inside that projected shadow and a fixed strip of exposed receiver.
        float const x = .5F + (fixture.world.sections.at(1).transform._41 + .45F) / 3.2F;
        require(region(x - .015F, x + .015F, 0, .56F, .66F) < .25 * region(.72F, .75F, 0, .56F, .66F),
                "The moving light-space projection no longer shadows the receiver.");
    } else if (name == "energy") {
        // E = pi under unit hemispherical radiance. Allow 2% for path
        // sampling and RGBE conversion, while rejecting energy duplication.
        constexpr std::array<double, 3> reflectance{1, .5, .25};
        for (unsigned c = 0; c < reflectance.size(); ++c) {
            require(std::abs(region(.05F, .95F, c) - reflectance[c]) < .02, "Diffuse white furnace response changed.");
        }
    } else if (name == "material") {
        require(region(.30F, .45F, 2) > 2 * region(.30F, .45F, 0), "The blue diffuse swatch lost its tint.");
    } else if (name == "penumbra") {
        require(region(.40F, .55F, 0) < .05 * region(.02F, .10F, 0), "Expected an umbra between the penumbrae.");
    } else if (name == "cornell") {
        require(region(.07F, .13F, 0) > region(.07F, .13F, 1) && region(.87F, .93F, 1) > region(.87F, .93F, 0),
                "The Cornell room lost its red and green walls.");
    }
}
} // namespace tajs::test::benchmark
