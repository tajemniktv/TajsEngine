#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/terrain.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/project/native_project.h"
#include "engine/scene/authoring.h"
#include "engine/scene/geometry_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
constexpr unsigned width = 65;
constexpr unsigned height = 49;

using tajs::test::require;

double radiance_sum(platform::LinearImage const& image) {
    double result = 0;
    for (std::size_t pixel = 0; pixel < image.pixels.size(); pixel += 4U) {
        for (unsigned channel = 0; channel < 3U; ++channel) {
            float const value = image.pixels[pixel + channel];
            require(std::isfinite(value), "Light visibility must produce finite linear radiance.");
            result += value;
        }
    }
    return result;
}

void require_same_radiance(platform::LinearImage const& actual, platform::LinearImage const& expected, std::string_view context) {
    test::require_close_images(actual, expected, 3, [](float, float right) { return 0.00002F * std::max(1.0F, std::abs(right)); }, context);
}

scene::RenderWorldSnapshot light_tree_world() {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.environment.strength = 0;
    world.lights.clear();
    auto receiver = test::section(1);
    test::set_scale(receiver, {4, 4, 0.2F});
    receiver.material.base_color = {0.6F, 0.5F, 0.4F};
    receiver.material.roughness = 0.7F;
    world.sections.push_back(receiver);

    scene::EvaluatedLight near_light;
    near_light.entity = 42;
    near_light.position = {0, 0, -3};
    near_light.properties.intensity = 40;
    near_light.properties.range = 10;
    near_light.properties.shadows = false;
    world.lights.push_back(near_light);
    return world;
}

void verify_light_tree(renderer::Renderer& viewer) {
    auto const single = light_tree_world();
    auto       dark = single;
    dark.lights.clear();
    auto populated = dark;
    // The contributing emitter lies beyond the linear fallback's eight-row threshold.
    // Finite, disjoint ranges exercise subtree skips without involving shadow providers.
    for (unsigned index = 0; index < 24U; ++index) {
        scene::EvaluatedLight distant;
        distant.entity = 1000U + index;
        float const sign = (index & 1U) == 0U ? 1.0F : -1.0F;
        distant.position = {sign * (80.0F + static_cast<float>(index) * 3.0F), static_cast<float>(index % 3U) * 8.0F, 20};
        distant.properties.range = 1;
        distant.properties.intensity = 1000;
        distant.properties.shadows = false;
        populated.lights.push_back(distant);
    }
    populated.lights.push_back(single.lights.front());
    auto reordered = populated;
    std::ranges::reverse(reordered.lights);

    struct Mode {
        char const*      label;
        renderer::Output output;
        bool             software_primary;
    };
    constexpr std::array modes{
        Mode{"Raster light-tree traversal", renderer::Output::Lighting, false},
        Mode{"Software-primary light-tree traversal", renderer::Output::Lighting, true},
        Mode{"Path-reference light-tree traversal", renderer::Output::PathReference, true},
    };
    for (auto const& mode : modes) {
        renderer::FrameOptions frame;
        frame.output = mode.output;
        (mode.software_primary ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(frame);
        frame.ambient_occlusion = false;
        frame.reference_bounces = 1;
        frame.reference_samples = 1;
        auto const capture = [&](scene::RenderWorldSnapshot const& world) {
            static_cast<void>(test::publish(viewer, world, true));
            viewer.draw(world.camera, frame);
            return viewer.capture_linear(mode.output);
        };

        auto const unlit = capture(dark);
        auto const baseline = capture(single);
        require(radiance_sum(baseline) > radiance_sum(unlit) + 1.0,
                "The light-tree fixture must contain measurable illumination from its sole nearby emitter.");
        std::vector<scene::EntityId> coverage;
        if (mode.output == renderer::Output::Lighting) {
            coverage = viewer.capture_surface_ids().pixels;
            require(std::ranges::count(coverage, scene::EntityId{1}) > 100,
                    "The light-tree fixture must cover a meaningful receiver area.");
        }
        require_same_radiance(capture(populated), baseline, mode.label);
        if (!coverage.empty()) {
            require(viewer.capture_surface_ids().pixels == coverage, "Adding distant lights must preserve every covered surface identity.");
        }
        require_same_radiance(capture(reordered), baseline, mode.label);
        if (!coverage.empty()) {
            require(viewer.capture_surface_ids().pixels == coverage,
                    "Reordering a large light table must preserve every covered surface identity.");
        }
    }
}

void verify_unoccluded_local_receiver(renderer::Renderer& viewer) {
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    world.camera.far_distance_m = 15;
    world.environment.strength = 0;
    world.lights.clear();
    auto receiver = test::section(1);
    test::set_scale(receiver, {6, 4, 0.1F});
    receiver.material.base_color = {0.6F, 0.5F, 0.4F};
    receiver.material.roughness = 0.7F;
    world.sections.push_back(receiver);

    scene::EvaluatedLight light;
    light.entity = 42;
    light.position = {2.2F, 1.6F, -0.5F};
    light.properties.intensity = 40;
    light.properties.range = 10;
    light.properties.shadows = true;
    light.properties.direction = {-2.2F, -1.6F, 0.5F};
    light.properties.inner_degrees = 65;
    light.properties.outer_degrees = 70;
    world.lights.push_back(light);

    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    for (auto const kind : {scene::LightKind::Point, scene::LightKind::Spot}) {
        world.lights.front().kind = kind;
        for (auto const technique : {renderer::Technique::Hard, renderer::Technique::Filtered}) {
            frame.technique = technique;
            world.sections.front().casts_shadows = false;
            static_cast<void>(test::publish(viewer, world, false));
            viewer.draw(world.camera, frame);
            auto const unshadowed = viewer.capture_linear();
            auto const ids = viewer.capture_surface_ids().pixels;
            require(std::ranges::count(ids, scene::EntityId{1}) > 500, "The local receiver fixture must cover a meaningful image area.");

            // A convex, flat receiver has an unobstructed line to this light.
            // Enabling its caster flag must not introduce shadow stripes, even
            // where the local-light projection crosses it at a grazing angle.
            world.sections.front().casts_shadows = true;
            static_cast<void>(test::publish(viewer, world, false));
            viewer.draw(world.camera, frame);
            auto const shadowed = viewer.capture_linear();
            unsigned   compared = 0;
            for (std::size_t pixel = 0; pixel < ids.size(); ++pixel) {
                if (ids[pixel] != 1 || unshadowed.pixels[pixel * 4U] < 0.001F) {
                    continue;
                }
                ++compared;
                for (unsigned channel = 0; channel < 3U; ++channel) {
                    auto const expected = unshadowed.pixels[pixel * 4U + channel];
                    auto const actual = shadowed.pixels[pixel * 4U + channel];
                    if (!std::isfinite(actual) || std::abs(actual - expected) > 0.01F * expected + 0.00001F) {
                        throw std::runtime_error(std::string(kind == scene::LightKind::Point ? "Point" : "Spot") +
                                                 (technique == renderer::Technique::Hard ? " hard" : " filtered") +
                                                 " shadow map darkened an unoccluded receiver at pixel " + std::to_string(pixel) + " (" +
                                                 std::to_string(actual) + " versus " + std::to_string(expected) + ").");
                    }
                }
            }
            require(compared > 500, "The local receiver fixture must contain measurable direct illumination.");
        }
    }
}

scene::RenderWorldSnapshot cascade_world() {
    auto world = test::world();
    world.camera.position = {0, 2.6F, -6};
    world.camera.pitch = -0.28F;
    world.camera.far_distance_m = 30;
    world.environment.strength = 0;
    world.lights.front().properties.direction = {-0.7F, 1, -0.4F};
    world.lights.front().properties.color = {1, 1, 1};
    world.lights.front().properties.intensity = 12;
    world.lights.front().properties.shadows = true;
    auto floor = test::section(1);
    test::set_scale(floor, {9, 0.15F, 9});
    test::set_translation(floor, {0, -0.075F, 1});
    floor.material.base_color = {0.65F, 0.65F, 0.65F};
    floor.material.roughness = 0.8F;
    world.sections.push_back(floor);
    auto caster = test::section(2);
    test::set_scale(caster, {1.3F, 1.3F, 1.3F});
    test::set_translation(caster, {0, 0.65F, 1});
    caster.material.base_color = {0.4F, 0.3F, 0.2F};
    world.sections.push_back(caster);
    return world;
}

void verify_directional_cascades(graphics::Device& device, std::filesystem::path const& assets) {
    auto                   world = cascade_world();
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.technique = renderer::Technique::Filtered;
    renderer::Renderer warm(device, assets);
    warm.resize(width, height);
    static_cast<void>(test::publish(warm, world, false));
    warm.draw(world.camera, frame);
    require(warm.frame_plan().executes(renderer::Stage::Shadow), "An uncached view must render directional shadow depth.");

    auto const fresh_capture = [&](scene::RenderWorldSnapshot const& current) {
        renderer::Renderer fresh(device, assets);
        fresh.resize(width, height);
        static_cast<void>(test::publish(fresh, current, false));
        auto control = frame;
        control.gpu_shadow_culling = false;
        fresh.draw(current.camera, control);
        return fresh.capture_linear();
    };

    world.camera.position = {2.1F, 2.7F, -5};
    world.camera.yaw = -0.35F;
    world.camera.pitch = -0.32F;
    // Move only the view: camera-dependent depth must refresh without scene republication.
    warm.draw(world.camera, frame);
    require(warm.frame_plan().executes(renderer::Stage::Shadow), "Moving the camera must refresh changed directional cascades.");
    EXPECT_TRUE(warm.frame_plan().executes(renderer::Stage::ShadowCulling));
    EXPECT_GT(warm.frame_plan().gpu_shadow_views, 0U);
    EXPECT_LE(warm.frame_plan().gpu_shadow_views, renderer::directional_cascade_count);
    EXPECT_EQ(warm.capture_shadow_culling_counts().size(), warm.frame_plan().dirty_shadow_views);
    auto const moved_camera = warm.capture_linear();
    require_same_radiance(moved_camera, fresh_capture(world), "Camera-moved warm versus fresh directional cascades");
    warm.draw(world.camera, frame);
    require(!warm.frame_plan().executes(renderer::Stage::Shadow), "An unchanged camera and caster set must reuse directional depth.");
    require_same_radiance(warm.capture_linear(), moved_camera, "Cached directional cascades");

    test::set_translation(world.sections[1], {0.9F, 0.65F, 1});
    static_cast<void>(test::publish(warm, world, false));
    warm.draw(world.camera, frame);
    require(warm.frame_plan().executes(renderer::Stage::Shadow), "Moving a caster must invalidate cached directional cascades.");
    auto const moved_caster = warm.capture_linear();
    auto const coverage = warm.capture_surface_ids().pixels;
    require_same_radiance(moved_caster, fresh_capture(world), "Caster-moved warm versus fresh directional cascades");

    // Verify the comparison actually exercises a visible cast shadow, rather than two equally lit images.
    world.sections[1].casts_shadows = false;
    auto const unshadowed = fresh_capture(world);
    double     shadow_contribution = 0;
    for (std::size_t pixel = 0; pixel < coverage.size(); ++pixel) {
        if (coverage[pixel] != 1) {
            continue;
        }
        for (unsigned channel = 0; channel < 3U; ++channel) {
            shadow_contribution += unshadowed.pixels[pixel * 4U + channel] - moved_caster.pixels[pixel * 4U + channel];
        }
    }
    require(std::isfinite(shadow_contribution) && shadow_contribution > 0.1,
            "The directional cascade fixture must expose a measurable caster shadow on the floor.");
}

platform::LinearImage lighting_image(renderer::Renderer& viewer, scene::RenderWorldSnapshot const& world,
                                     renderer::FrameOptions const& frame) {
    static_cast<void>(test::publish(viewer, world, true));
    viewer.draw(world.camera, frame);
    return viewer.capture_linear();
}

void require_receiver_shadow(platform::LinearImage const& lit, platform::LinearImage const& shadowed,
                             std::vector<scene::EntityId> const& ids, std::string_view context) {
    double   difference = 0;
    unsigned covered = 0;
    for (std::size_t pixel = 0; pixel < ids.size(); ++pixel) {
        if (ids[pixel] != 1) {
            continue;
        }
        ++covered;
        for (unsigned channel = 0; channel < 3U; ++channel) {
            difference += lit.pixels[pixel * 4U + channel] - shadowed.pixels[pixel * 4U + channel];
        }
    }
    if (covered <= 100 || !std::isfinite(difference) || difference <= 0.1) {
        throw std::runtime_error(std::string(context) + ": the fixture must expose a measurable cast shadow on the receiver.");
    }
}

void verify_imported_light_boundaries(graphics::Device& device, std::filesystem::path const& shaders) {
    auto world = cascade_world();
    world.sections.front().mesh = assets::primitive_mesh(assets::PrimitiveKind::Plane);
    test::set_translation(world.sections.front(), {0, 0, 1});
    world.sections.front().casts_shadows = false;
    scene::EvaluatedLight emitter;
    emitter.entity = 20;
    emitter.kind = scene::LightKind::Directional;
    emitter.properties.direction = world.lights.front().properties.direction;
    emitter.properties.intensity = world.lights.front().properties.intensity;
    world.lights.front().properties.intensity = 0;
    world.lights.front().properties.shadows = false;
    world.lights.push_back(emitter);
    renderer::Renderer warm(device, shaders);
    warm.resize(width, height);
    for (bool software : {false, true}) {
        renderer::FrameOptions frame;
        frame.ambient_occlusion = false;
        (software ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(frame);
        for (auto kind : {scene::LightKind::Directional, scene::LightKind::Spot}) {
            auto& light = world.lights.back();
            light.kind = kind;
            light.properties.shadows = true;
            if (kind == scene::LightKind::Spot) {
                light.position = {1, 4, -1};
                light.properties.direction = {0, -1, 0};
                light.properties.intensity = 60;
                light.properties.range = 0;
                light.properties.inner_degrees = 0;
                light.properties.outer_degrees = 90;
            } else {
                light.properties.direction = emitter.properties.direction;
                light.properties.intensity = emitter.properties.intensity;
            }
            auto const shadowed = lighting_image(warm, world, frame);
            auto const ids = warm.capture_surface_ids().pixels;
            light.properties.shadows = false;
            auto const lit = lighting_image(warm, world, frame);
            require_receiver_shadow(lit, shadowed, ids,
                                    kind == scene::LightKind::Spot ? "Unbounded hemispherical spotlight"
                                                                   : "Additional directional emitter");
            light.properties.shadows = true;
            test::set_translation(world.sections[1], {.7F, 1.4F, 1});
            auto const         moved = lighting_image(warm, world, frame);
            renderer::Renderer fresh(device, shaders);
            fresh.resize(width, height);
            require_same_radiance(moved, lighting_image(fresh, world, frame), "Updated bounds and cached imported-light shadows");
            test::set_translation(world.sections[1], {.7F, .65F, 1});
        }
    }
}

void verify_sun_shadow_case(graphics::Device& device, std::filesystem::path const& asset_directory, renderer::Renderer& warm,
                            scene::RenderWorldSnapshot world, renderer::FrameOptions frame, std::string const& context, bool diagnostic) {
    world.lights.front().properties.shadows = true;
    auto const shadowed = lighting_image(warm, world, frame);
    auto const ids = warm.capture_surface_ids().pixels;
    world.lights.front().properties.shadows = false;
    auto const disabled = lighting_image(warm, world, frame);
    require(warm.capture_surface_ids().pixels == ids, "Toggling sun shadows must preserve every visible surface identity.");
    require_receiver_shadow(disabled, shadowed, ids, context);

    renderer::Renderer fresh(device, asset_directory);
    fresh.resize(width, height);
    require_same_radiance(disabled, lighting_image(fresh, world, frame), context + " warm versus fresh disabled sun shadows");
    world.lights.front().properties.shadows = true;
    require_same_radiance(lighting_image(warm, world, frame), shadowed, context + " reenabled sun shadows");

    auto no_casters = world;
    for (auto& section : no_casters.sections) {
        section.casts_shadows = false;
    }
    require_same_radiance(disabled, lighting_image(warm, no_casters, frame), context + " disabled sun versus no casters");
    if (!diagnostic) {
        return;
    }

    frame.output = renderer::Output::Visibility;
    auto const visibility = [&](scene::RenderWorldSnapshot const& current) {
        static_cast<void>(test::publish(warm, current, true));
        warm.draw(current.camera, frame);
        return warm.capture();
    };
    auto const occluded = visibility(world);
    world.lights.front().properties.shadows = false;
    auto const unoccluded = visibility(world);
    auto const baseline = visibility(no_casters);
    unsigned   changed = 0;
    for (std::size_t pixel = 0; pixel < ids.size(); ++pixel) {
        if (ids[pixel] != 1) {
            continue;
        }
        changed += unoccluded[pixel * 4U] > occluded[pixel * 4U] ? 1U : 0U;
        for (unsigned channel = 0; channel < 3U; ++channel) {
            if (unoccluded[pixel * 4U + channel] != baseline[pixel * 4U + channel] || unoccluded[pixel * 4U + channel] != 255U) {
                throw std::runtime_error(context + ": disabled sun shadows must report full receiver visibility.");
            }
        }
    }
    require(changed > 4, "The visibility diagnostic must expose the sun shadow flag on a genuinely occluded receiver.");
}

void verify_sun_shadow_flag(graphics::Device& device, std::filesystem::path const& asset_directory) {
    auto world = cascade_world();
    world.sections.front().mesh = assets::primitive_mesh(assets::PrimitiveKind::Plane);
    test::set_translation(world.sections.front(), {0, 0, 1});
    world.sections.front().casts_shadows = false;
    renderer::Renderer warm(device, asset_directory);
    warm.resize(width, height);
    constexpr std::array names{"hard", "filtered", "soft", "ray"};
    for (bool software : {false, true}) {
        for (auto technique : {renderer::Technique::Hard, renderer::Technique::Filtered, renderer::Technique::ContactHardening,
                               renderer::Technique::RayTraced}) {
            renderer::FrameOptions frame;
            frame.ambient_occlusion = false;
            (software ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(frame);
            frame.technique = technique;
            auto const context = std::string(software ? "Software primary " : "Raster primary ") + names[static_cast<unsigned>(technique)];
            verify_sun_shadow_case(device, asset_directory, warm, world, frame, context, true);
        }
    }

    // The light reaches the camera-facing receiver from behind. Only the
    // diffuse-transmission branch contributes, including its separate shadow ray.
    auto backlit = test::world();
    backlit.camera.position = {0, 0, -4};
    backlit.camera.far_distance_m = 15;
    backlit.environment.strength = 0;
    backlit.lights.front().properties.direction = {0.5F, 0.3F, 1};
    backlit.lights.front().properties.color = {1, 1, 1};
    backlit.lights.front().properties.intensity = 12;
    auto receiver = test::section(1, assets::PrimitiveKind::Plane);
    DirectX::XMStoreFloat4x4(&receiver.transform, DirectX::XMMatrixScaling(3, 1, 3) * DirectX::XMMatrixRotationX(-DirectX::XM_PIDIV2));
    receiver.casts_shadows = false;
    receiver.material.base_color = {0.6F, 0.5F, 0.4F};
    receiver.material.diffuse_transmission = 1;
    backlit.sections.push_back(receiver);
    auto blocker = test::section(2);
    test::set_scale(blocker, {0.9F, 0.9F, 0.3F});
    test::set_translation(blocker, {0.5F, 0.3F, 1});
    backlit.sections.push_back(blocker);
    for (bool software : {false, true}) {
        renderer::FrameOptions frame;
        frame.ambient_occlusion = false;
        (software ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(frame);
        for (auto const technique : {renderer::Technique::Hard, renderer::Technique::Filtered, renderer::Technique::ContactHardening,
                                     renderer::Technique::RayTraced}) {
            frame.technique = technique;
            auto const context =
                std::string(software ? "Software primary backlit " : "Raster primary backlit ") + names[static_cast<unsigned>(technique)];
            verify_sun_shadow_case(device, asset_directory, warm, backlit, frame, context, false);
        }
    }

    world.lights.front().properties.intensity = 0;
    world.lights.front().properties.shadows = false;
    scene::EvaluatedLight local;
    local.entity = 42;
    local.position = {-2, 3, -1};
    local.properties.intensity = 90;
    local.properties.range = 15;
    local.properties.shadows = true;
    world.lights.push_back(local);
    for (bool software : {false, true}) {
        for (auto technique : {renderer::Technique::Filtered, renderer::Technique::RayTraced}) {
            renderer::FrameOptions frame;
            frame.ambient_occlusion = false;
            (software ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(frame);
            frame.technique = technique;
            world.lights.front().properties.shadows = false;
            world.lights.back().properties.shadows = true;
            auto const local_shadow = lighting_image(warm, world, frame);
            auto const ids = warm.capture_surface_ids().pixels;
            world.lights.front().properties.shadows = true;
            require_same_radiance(lighting_image(warm, world, frame), local_shadow, "Sun flag must not alter local-light shadows");
            world.lights.back().properties.shadows = false;
            world.lights.front().properties.shadows = false;
            auto const no_local_shadow = lighting_image(warm, world, frame);
            require_receiver_shadow(no_local_shadow, local_shadow, ids, "Independent local-light shadow flag");
        }
    }
}

void verify_clear_slope(renderer::Renderer& viewer) {
    using namespace renderer;
    auto world = cascade_world();
    world.sections.resize(1);
    world.camera.position = {19, 28, -81};
    world.camera.pitch = -.32F;
    world.camera.yaw = -.25F;
    world.camera.near_distance_m = .05F;
    world.camera.far_distance_m = 250.F;
    assets::TerrainSource ground{.columns = 33U, .rows = 33U, .width_m = 64.F, .depth_m = 64.F, .heights = {}};
    for (unsigned z = 0; z < ground.rows; ++z) {
        for (unsigned x = 0; x < ground.columns; ++x) {
            ground.heights.push_back(static_cast<float>(std::abs(static_cast<int>(x) - 16) + z) / 64.F);
        }
    }
    auto& receiver = world.sections.front();
    receiver = test::section(1);
    receiver.mesh = assets::build_terrain_mesh(ground);
    receiver.authored_outward_normals = false;
    receiver.material.double_sided = true;
    test::set_translation(receiver, {-4, 10, -38});
    for (auto const& provider : test::primary_cases) {
        FrameOptions frame{.ambient_occlusion = false, .reference_samples = 1U, .reference_bounces = 1U};
        provider.apply(frame);
        for (auto const& [technique, path] :
             {std::pair{Technique::Hard, false}, std::pair{Technique::Filtered, false}, std::pair{Technique::ContactHardening, false},
              std::pair{Technique::RayTraced, false}, std::pair{Technique::RayTraced, true}}) {
            frame.technique = technique;
            frame.path_transport = path;
            world.lights.front().properties.shadows = false;
            auto const lit = lighting_image(viewer, world, frame);
            world.lights.front().properties.shadows = true;
            auto const shaded = lighting_image(viewer, world, frame);
            // Both sides of the shallow valley face the sun. Ignore sub-percent
            // arithmetic differences, but catch even isolated self-intersections.
            unsigned darkened = 0, covered = 0;
            for (std::size_t i = 0; i < lit.pixels.size(); i += 4) {
                if (lit.pixels[i] > .01F) {
                    ++covered;
                    darkened += shaded.pixels[i] < .99F * lit.pixels[i] ? 1U : 0U;
                }
            }
            EXPECT_GT(covered, 300U);
            EXPECT_EQ(darkened, 0U) << "primary " << provider.label << ", technique " << static_cast<unsigned>(technique) << ", path "
                                    << frame.path_transport;
        }
    }
}

void verify_terrain_shadows_and_global_controls(renderer::Renderer& renderer) {
    using namespace renderer;
    auto                  world = cascade_world();
    assets::TerrainSource ground{.columns = 17U, .rows = 17U, .width_m = 9.0F, .depth_m = 9.0F, .heights = {}};
    ground.heights.resize(ground.rows * ground.columns);
    auto& receiver = world.sections.front();
    receiver = test::section(1);
    receiver.mesh = assets::build_terrain_mesh(ground);
    receiver.authored_outward_normals = false;
    receiver.material.base_color = {.55F, .55F, .55F};
    receiver.material.roughness = .8F;
    test::set_translation(receiver, {0, 0, 1});

    FrameOptions frame{.ambient_occlusion = false, .reference_samples = 1U, .reference_bounces = 1U};
    world.sections.back().casts_shadows = false;
    auto const no_caster = lighting_image(renderer, world, frame);
    auto const ids = renderer.capture_surface_ids().pixels;
    world.sections.back().casts_shadows = true;
    for (auto const technique : {Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
        frame.technique = technique;
        auto const shaded = lighting_image(renderer, world, frame);
        require_receiver_shadow(no_caster, shaded, ids, "Directional shadow on authored heightfield");
    }

    frame.technique = Technique::Off;
    require_same_radiance(lighting_image(renderer, world, frame), no_caster, "Global shadows Off versus caster excluded");
    require(renderer.frame_plan().visibility.effective == FrameProvider::UnoccludedLights &&
                !renderer.frame_plan().executes(Stage::Shadow) && !renderer.frame_plan().executes(Stage::LocalShadows),
            "Global shadows Off must leave incident illumination and skip shadow maps.");

    frame.path_transport = true;
    for (bool const software : {false, true}) {
        (software ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(frame);
        frame.technique = Technique::RayTraced;
        auto const shaded = lighting_image(renderer, world, frame);
        world.sections.back().casts_shadows = false;
        auto const lit = lighting_image(renderer, world, frame);
        world.sections.back().casts_shadows = true;
        require_receiver_shadow(lit, shaded, ids, "Path direct shadow on authored heightfield");
        frame.technique = Technique::Off;
        require_same_radiance(lighting_image(renderer, world, frame), lit, "Path shadows Off versus caster excluded");
    }

    frame.path_transport = false;
    tajs::test::visibility_buffer.apply(frame);
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    require_same_radiance(lighting_image(renderer, world, frame), no_caster, "Diffuse indirect Off with direct-only light");
    world.environment.strength = 1;
    auto const diffuse_off = lighting_image(renderer, world, frame);
    require(renderer.frame_plan().diffuse.effective == FrameProvider::DiffuseIndirectOff && !renderer.frame_plan().uses_probes,
            "Diffuse indirect Off must omit environment diffuse and probes.");
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    auto const diffuse_on = lighting_image(renderer, world, frame);
    require_receiver_shadow(diffuse_on, diffuse_off, ids, "Diffuse environment contribution on the terrain");
}

void verify_multiple_directionals(renderer::FrameOptions const& frame) {
    using namespace DirectX;
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    assets::AssetDatabase assets;
    auto                  document = scene::create_default_scene(cascade_world().camera);
    auto const            red = document.entities()[1];
    auto const            blue = scene::create_entity(document, assets, scene::EntityTemplate::DirectionalLight, {});
    auto const            floor = scene::create_entity(document, assets, scene::EntityTemplate::Plane, {0, 0, 1});
    auto const            caster = scene::create_entity(document, assets, scene::EntityTemplate::Box, {0, .65F, 1});
    document.active_environment = scene::create_entity(document, assets, scene::EntityTemplate::Environment, {});
    // Isolate independent directional shadowing without celestial lighting.
    document.patch<scene::Environment>(document.active_environment, [](auto& environment) {
        environment.source = scene::EnvironmentSource::None;
        environment.sky_clock.reset();
        environment.strength = 0;
    });
    document.patch<scene::StaticMeshComponent>(floor, [](auto& mesh) { mesh.casts_shadows = false; });
    document.patch<scene::TransformComponent>(floor, [](auto& pose) { XMStoreFloat4x4(&pose.local_basis, XMMatrixScaling(9, 1, 9)); });
    document.patch<scene::TransformComponent>(caster,
                                              [](auto& pose) { XMStoreFloat4x4(&pose.local_basis, XMMatrixScaling(1.3F, 1.3F, 1.3F)); });
    auto const set_light = [&](scene::EntityId id, XMFLOAT3 color, float intensity, FXMVECTOR forward) {
        document.patch<scene::TransformComponent>(
            id, [&](auto& pose) { XMStoreFloat4x4(&pose.local_basis, scene::forward_rotation(forward)); });
        document.patch<scene::LightComponent>(id, [&](auto& light) {
            light.properties.color = color;
            light.properties.intensity = intensity;
            light.properties.shadows = true;
        });
    };
    set_light(red, {1, 0, 0}, 6, XMVectorSet(.7F, -1, .4F, 0));
    set_light(blue, {0, 0, 1}, 8, XMVectorSet(-.8F, -1, .5F, 0));

    auto const capture = [&](scene::SceneDocument const& level) {
        auto world = scene::extract_render_world(level, assets);
        test::publish(viewer, world, true);
        viewer.draw(world.camera, frame);
        return viewer.capture_linear(frame.output);
    };
    auto const                authored = capture(document);
    test::TestDirectory const directory;
    auto const                path = directory.path() / "Lighting.tproject";
    auto                      catalog = assets;
    auto                      startup = catalog.create("Two directional lights", assets::SceneAsset{document});
    scene::create_native_project(path, "Lighting", catalog, startup);
    auto reopened = scene::open_scene(path);
    document = std::move(reopened.document);
    assets = std::move(reopened.assets);
    EXPECT_EQ(document.get<scene::LightComponent>(blue).kind, scene::LightKind::Directional);
    auto const shadowed = capture(document);
    require_same_radiance(shadowed, authored, "Saved and reopened directional lighting");
    if (frame.output == renderer::Output::PathReference) {
        require(viewer.frame_plan().output_producer.effective == renderer::FrameProvider::PathIntegration &&
                    viewer.frame_plan().primary.effective == renderer::FrameProvider::SoftwarePrimary,
                "The reference image must trace independent primary rays.");
    } else {
        require(tajs::test::visibility_buffer.matches(viewer.frame_plan()), "The requested raster surface provider must be active.");
    }

    for (auto const [entity, channel] : {std::pair{red, 0U}, std::pair{blue, 2U}}) {
        auto const other_channel = 2U - channel;
        document.patch<scene::LightComponent>(entity, [](auto& light) { light.properties.shadows = false; });
        auto const unshadowed = capture(document);
        double     shadow_effect = 0.0;
        double     unchanged_channel_error = 0.0;
        for (std::size_t offset = 0; offset < shadowed.pixels.size(); offset += 4U) {
            shadow_effect += unshadowed.pixels[offset + channel] - shadowed.pixels[offset + channel];
            unchanged_channel_error += std::abs(unshadowed.pixels[offset + other_channel] - shadowed.pixels[offset + other_channel]);
        }
        require(std::isfinite(shadow_effect) && shadow_effect > 0.1 && unchanged_channel_error < 0.01,
                "Each directional shadow flag must affect its own color, including when the first light disables shadows.");
        document.patch<scene::LightComponent>(entity, [](auto& light) { light.properties.shadows = true; });
    }

    auto const blue_pose = document.get<scene::TransformComponent>(blue);
    document.patch<scene::TransformComponent>(
        blue, [](auto& pose) { XMStoreFloat4x4(&pose.local_basis, scene::forward_rotation(XMVectorSet(.6F, -.5F, .8F, 0))); });
    auto const redirected = capture(document);
    document.set(blue, blue_pose);
    document.patch<scene::LightComponent>(blue, [](auto& light) { light.properties.intensity *= 2; });
    auto const brighter = capture(document);
    document.patch<scene::LightComponent>(blue, [](auto& light) { light.properties.intensity = 0; });
    auto const zero_blue = capture(document);
    document.patch<scene::LightComponent>(blue, [](auto& light) { light.properties.intensity = 8; });
    scene::apply_property_edit(document, {blue, "visibility.visible", "false"});
    auto const hidden = capture(document);
    require_same_radiance(hidden, zero_blue, "Hiding the second directional must remove its entire contribution");
    double blue_radiance = 0.0;
    double blue_direction_effect = 0.0;
    for (std::size_t offset = 0; offset < shadowed.pixels.size(); offset += 4U) {
        auto const original = shadowed.pixels[offset + 2U];
        auto const background = hidden.pixels[offset + 2U];
        blue_radiance += original - background;
        blue_direction_effect += std::abs(redirected.pixels[offset + 2U] - original);
        require(std::abs((brighter.pixels[offset + 2U] - background) - 2.0F * (original - background)) < .001F &&
                    std::abs(brighter.pixels[offset] - shadowed.pixels[offset]) < .001F &&
                    std::abs(hidden.pixels[offset] - shadowed.pixels[offset]) < .001F &&
                    std::abs(redirected.pixels[offset] - shadowed.pixels[offset]) < .001F,
                "Directional intensity, visibility and rotation must affect only that light.");
    }
    require(std::isfinite(blue_radiance) && blue_radiance > 1.0, "Both lights must contribute visible radiance.");
    require(std::isfinite(blue_direction_effect) && blue_direction_effect > 0.1, "Rotating the second directional must move its lighting.");
    device.wait_idle();
}
} // namespace

TEST(RendererLightVisibilityGpu, ReceiverDiagnostics) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = light_tree_world();
    world.environment.strength = 1.F;
    world.sections.front().bounds = test::bounds(world.sections.front());
    world.bounds = world.sections.front().bounds;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        frame.output = Output::Lighting;
        frame.debug_light = 0;
        provider.apply(frame);
        frame.visible_background = frame.surface_emission = frame.transmission = frame.participating_media = false;
        frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
        frame.specular_indirect = scene::SpecularIndirect::Environment;
        frame.environment_lighting = true;
        viewer.set_capture_world(world, {&frame, 1});
        auto capture = [&](Output diagnostic, unsigned light = 0U) {
            frame.output = diagnostic;
            frame.debug_light = light;
            viewer.draw(world.camera, frame);
            EXPECT_EQ(viewer.frame_plan().effective.indirect_debug, contribution_mode(diagnostic));
            EXPECT_TRUE(provider.matches(viewer.frame_plan()));
            auto       image = viewer.capture_linear(diagnostic);
            auto const display = viewer.capture();
            EXPECT_EQ(display.size(), image.pixels.size());
            for (std::size_t i = 0; i < std::min(display.size(), image.pixels.size()); ++i) {
                if (i % 4 == 3)
                    continue;
                float expected = image.pixels[i];
                if (diagnostic != Output::InvalidValues && diagnostic != Output::PreExposure && diagnostic != Output::ShadowVisibility) {
                    float const mapped = std::max(0.F, expected) / (1.F + std::max(0.F, expected));
                    expected = mapped <= .0031308F ? 12.92F * mapped : 1.055F * std::pow(mapped, 1.F / 2.4F) - .055F;
                }
                if (!(std::abs(display[i] - expected * 255.F) <= 1.F)) {
                    ADD_FAILURE() << "Diagnostic " << static_cast<unsigned>(diagnostic) << " channel offset " << i << " expected "
                                  << expected * 255.F << " received " << unsigned(display[i]);
                    break;
                }
            }
            return image;
        };
        auto const combined = capture(Output::Lighting);
        for (auto output : {Output::FinalHdr, Output::InvalidValues, Output::SceneLuminance, Output::PreExposure}) {
            auto image = capture(output);
            ASSERT_EQ(image.pixels.size(), combined.pixels.size());
            for (size_t i = 0; i < image.pixels.size(); i += 4) {
                auto p = combined.pixels.data() + i;
                for (unsigned c = 0; c < 3; ++c) {
                    float expected = output == Output::FinalHdr        ? p[c]
                                     : output == Output::InvalidValues ? 0.F
                                     : output == Output::PreExposure   ? 1.F
                                                                       : .2126F * p[0] + .7152F * p[1] + .0722F * p[2];
                    ASSERT_NEAR(image.pixels[i + c], expected, .0001F);
                }
            }
        }
        auto const diffuse = capture(Output::DirectDiffuse);
        auto const specular = capture(Output::DirectSpecular);
        auto const sky_diffuse = capture(Output::EnvironmentDiffuse);
        auto const sky_specular = capture(Output::EnvironmentSpecular);
        EXPECT_GT(radiance_sum(diffuse), 0.);
        EXPECT_GT(radiance_sum(specular), 0.);
        EXPECT_GT(radiance_sum(sky_diffuse), 0.);
        EXPECT_GT(radiance_sum(sky_specular), 0.);
        for (std::size_t i = 0; i < combined.pixels.size(); ++i) {
            if (i % 4 == 3)
                continue;
            float const sum = diffuse.pixels[i] + specular.pixels[i] + sky_diffuse.pixels[i] + sky_specular.pixels[i];
            ASSERT_NEAR(sum, combined.pixels[i], .003F * std::max(1.F, sum)) << i;
        }
        // Local-only worlds reserve an inert slot zero for the primary sun.
        EXPECT_EQ(radiance_sum(capture(Output::ShadowVisibility, 0)), 0.);
        auto const visible = capture(Output::ShadowVisibility, 1);
        EXPECT_EQ(visible.pixels[(width * height / 2) * 4], 1.F);
        for (unsigned slot : {2U, 1024U}) {
            frame.debug_light = slot;
            viewer.draw(world.camera, frame);
            auto const& plan = viewer.frame_plan();
            EXPECT_EQ(plan.requested.debug_light, slot);
            EXPECT_EQ(plan.availability.light_slots, 2U);
            EXPECT_FALSE(plan.available());
            EXPECT_EQ(plan.output_producer.fallback, FrameFallback::LightSlotUnavailable);
            EXPECT_FALSE(plan.executes(Stage::Lighting));
            EXPECT_THROW(static_cast<void>(viewer.capture_linear(Output::ShadowVisibility)), std::logic_error);
        }
        EXPECT_EQ(capture(Output::ShadowVisibility, 1).pixels, visible.pixels);
    }
    device.wait_idle();
}

TEST(RendererLightVisibilityGpu, Contracts) {
    auto             validation = tajs::test::validation();
    graphics::Device device(validation);
    {
        renderer::Renderer viewer(device, tajs::test::shader_assets());
        viewer.resize(width, height);
        verify_light_tree(viewer);
        verify_unoccluded_local_receiver(viewer);
    }
    verify_directional_cascades(device, tajs::test::shader_assets());
    verify_sun_shadow_flag(device, tajs::test::shader_assets());
    verify_imported_light_boundaries(device, tajs::test::shader_assets());
    device.wait_idle();
}

TEST(RendererLightVisibilityGpu, DirectionalLightsVisibilityBuffer) {
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.technique = renderer::Technique::Filtered;
    verify_multiple_directionals(frame);
}

TEST(RendererLightVisibilityHardware, HeightfieldAndGlobalControls) {
    graphics::Device   device(test::validation());
    renderer::Renderer renderer(device, test::shader_assets());
    renderer.resize(width, height);
    verify_terrain_shadows_and_global_controls(renderer);
    verify_clear_slope(renderer);
}

TEST(RendererShadowPages, ConservativeProjection) {
    using Maps = renderer::LocalShadowMaps;
    DirectX::XMFLOAT4X4 identity;
    DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
    EXPECT_EQ(Maps::caster_pages(identity, {{-2, -2, .5F}, {-1.5F, -1.5F, 1}}), 0U);
    EXPECT_EQ(Maps::caster_pages(identity, {{-.9F, .8F, .5F}, {-.8F, .9F, 1}}), 1U);
    EXPECT_EQ(Maps::caster_pages(identity, {{.8F, -.9F, .5F}, {.9F, -.8F, 1}}), std::uint64_t{1} << 63);
    // Both neighbors at each exact tile edge need refreshing.
    EXPECT_EQ(Maps::caster_pages(identity, {{0, 0, .5F}, {0, 0, .5F}}), std::uint64_t{0x303} << 27);
    EXPECT_EQ(Maps::caster_pages(identity, {{1, 0, 0}, {-1, 0, 0}}), Maps::all_pages);
    DirectX::XMFLOAT4X4 projection;
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixPerspectiveFovLH(DirectX::XM_PIDIV2, 1, .1F, 10));
    EXPECT_EQ(Maps::caster_pages(projection, {{-.5F, -.5F, -1}, {.5F, .5F, 1}}), Maps::all_pages);
}

TEST(RendererLightVisibilityHardware, ScratchAdmissionPreservesLighting) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(128, 96);
    auto world = test::world();
    world.sections = {test::section(1)};
    world.camera.position = {0, 0, -5};
    world.lights.clear();
    scene::EvaluatedLight light;
    light.entity = 41;
    light.position = {-3, 1, -3};
    light.properties.intensity = 250;
    light.properties.shadows = true;
    world.lights.push_back(light);
    FrameOptions frame{.technique = Technique::Filtered, .ambient_occlusion = false};
    frame.gpu_occlusion_culling = true;
    frame.capture_occlusion_counts = true;
    frame.gpu_frustum_culling = false;
    device.set_optional_resources_enabled(false);
    auto const before = device.gpu_memory_snapshot().admission.denials;
    test::publish(viewer, world, false);
    viewer.draw(world.camera, frame);
    auto const& denied = viewer.frame_plan();
    EXPECT_TRUE(denied.requested.gpu_occlusion_culling);
    EXPECT_TRUE(denied.requested.gpu_shadow_culling);
    EXPECT_TRUE(denied.executes(Stage::DepthPrepass));
    EXPECT_FALSE(denied.executes(Stage::DepthPyramid));
    EXPECT_FALSE(denied.executes(Stage::OcclusionCulling));
    EXPECT_FALSE(denied.executes(Stage::ShadowCulling));
    EXPECT_GT(denied.dirty_shadow_views, 0U);
    EXPECT_EQ(denied.gpu_shadow_views, 0U);
    EXPECT_TRUE(viewer.capture_shadow_culling_counts().empty());
    EXPECT_EQ(device.gpu_memory_snapshot().admission.denials, before + 2);
    auto const fallback = viewer.capture_linear();
    EXPECT_GT(radiance_sum(fallback), 0.0);
    auto const ids = viewer.capture_surface_ids().pixels;
    device.set_optional_resources_enabled(true);
    device.set_optional_growth_limit(8U * 1024U * 1024U);
    // Invalidate the cached light through a real scene change before retrying.
    world.lights[0].position.x += 1;
    test::publish(viewer, world, false);
    viewer.draw(world.camera, frame);
    EXPECT_TRUE(viewer.frame_plan().executes(Stage::DepthPyramid));
    EXPECT_GT(viewer.frame_plan().gpu_shadow_views, 0U);
    world.lights[0].position.x -= 1;
    test::publish(viewer, world, false);
    viewer.draw(world.camera, frame);
    EXPECT_TRUE(viewer.frame_plan().executes(Stage::OcclusionCulling));
    EXPECT_TRUE(viewer.frame_plan().executes(Stage::ShadowCulling));
    require_same_radiance(viewer.capture_linear(), fallback, "Direct draw fallback during optional allocation pressure");
    EXPECT_EQ(viewer.capture_surface_ids().pixels, ids);

    device.wait_idle();
    auto const warm = device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Visibility);
    viewer.resize(193, 127);
    device.set_optional_resources_enabled(false);
    viewer.draw(world.camera, frame);
    EXPECT_FALSE(viewer.frame_plan().executes(Stage::DepthPyramid));
    device.wait_idle();
    auto const cold = device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Visibility);
    EXPECT_LT(cold.allocated_bytes, warm.allocated_bytes);
    auto const resized = viewer.capture_linear();
    device.set_optional_resources_enabled(true);
    device.set_optional_growth_limit(8U * 1024U * 1024U);
    viewer.draw(world.camera, frame);
    EXPECT_TRUE(viewer.frame_plan().executes(Stage::DepthPyramid));
    require_same_radiance(viewer.capture_linear(), resized, "Retry occlusion after retiring incompatible depth");
}

TEST(RendererLightVisibilityHardware, OffCameraCasterCulling) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         direct(device, test::shader_assets(), resources), culled(device, test::shader_assets(), resources);
    direct.resize(width, height);
    culled.resize(width, height);

    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.vertical_fov_degrees = 32.F;
    world.environment.strength = 0;
    world.lights.clear();
    scene::EvaluatedLight light;
    light.entity = 40;
    light.position = {-6, 0, -5};
    light.properties.intensity = 350;
    light.properties.shadows = true;
    light.properties.range = 0; // Infinite far plane.
    world.lights.push_back(light);

    auto receiver = test::section(1);
    test::set_scale(receiver, {6.F, 5.F, .1F});
    receiver.casts_shadows = false;
    auto blocker = receiver;
    blocker.id = 0xFFFF'0000'0000'0001ULL;
    blocker.casts_shadows = true;
    test::set_translation(blocker, {-3.3F, 0, -2.75F});
    test::set_scale(blocker, {-.7F, 1.F, .35F});
    auto ignored = blocker;
    ignored.id = 3;
    ignored.casts_shadows = false;
    test::set_translation(ignored, {9, 0, 0});
    world.sections = {receiver, blocker, ignored};

    FrameOptions frame{.technique = Technique::Filtered, .ambient_occlusion = false};
    auto const   compare = [&] {
        test::publish(direct, world, false);
        test::publish(culled, world, false);
        auto control = frame;
        control.gpu_frustum_culling = control.gpu_occlusion_culling = control.gpu_shadow_culling = false;
        direct.draw(world.camera, control);
        culled.draw(world.camera, frame);
        EXPECT_FALSE(direct.frame_plan().executes(Stage::ShadowCulling));
        EXPECT_TRUE(direct.capture_shadow_culling_counts().empty());
        auto const image = culled.capture_linear();
        require_same_radiance(image, direct.capture_linear(), "Off-camera blocker versus all casters");
        EXPECT_EQ(culled.capture_surface_ids().pixels, direct.capture_surface_ids().pixels);
        if (frame.gpu_frustum_culling) {
            EXPECT_EQ(culled.capture_culling_counts(), std::vector<unsigned>{1U});
        } else {
            EXPECT_FALSE(culled.frame_plan().executes(Stage::Culling));
            EXPECT_TRUE(culled.frame_plan().executes(Stage::ShadowCulling));
        }
        return image;
    };

    for (bool wave : {false, true}) {
        SCOPED_TRACE(wave);
        frame.wave_culling = wave;
        world.sections[1].casts_shadows = true;
        auto const  shadowed = compare();
        auto const& plan = culled.frame_plan();
        ASSERT_TRUE(plan.executes(Stage::ShadowCulling));
        EXPECT_EQ(plan.effective.wave_culling, wave && device.capabilities().wave_operations);
        auto const shadow_counts = culled.capture_shadow_culling_counts();
        EXPECT_EQ(plan.gpu_shadow_views, plan.dirty_shadow_views);
        ASSERT_EQ(shadow_counts.size(), plan.dirty_shadow_views);
        ASSERT_GE(shadow_counts.size(), 6U);
        unsigned kept = 0U;
        for (auto const& counts : std::span(shadow_counts).last(6)) {
            ASSERT_EQ(counts.size(), 1U);
            EXPECT_LE(counts.front(), 1U);
            kept += counts.front();
        }
        EXPECT_GT(kept, 0U);
        EXPECT_LT(kept, 6U);

        auto const ids = culled.capture_surface_ids().pixels;
        culled.draw(world.camera, frame);
        EXPECT_FALSE(culled.frame_plan().executes(Stage::ShadowCulling));
        EXPECT_EQ(culled.frame_plan().dirty_shadow_views, 0U);
        EXPECT_TRUE(culled.capture_shadow_culling_counts().empty());

        // Only the caster bit changes. All formerly occupied faces must
        // clear even when the new indirect count is zero.
        world.sections[1].casts_shadows = false;
        auto const lit = compare();
        require_receiver_shadow(lit, shadowed, ids, "Culled off-camera point shadow");
        auto const cleared = culled.capture_shadow_culling_counts();
        ASSERT_EQ(cleared.size(), shadow_counts.size());
        for (auto const& counts : cleared)
            EXPECT_EQ(counts, std::vector<unsigned>{0U});
    }

    // One finite cone instead of six infinite faces, with no camera cull.
    auto& spot = world.lights.front();
    spot.kind = scene::LightKind::Spot;
    spot.properties.inner_degrees = 22;
    spot.properties.outer_degrees = 36;
    spot.properties.range = 18;
    DirectX::XMStoreFloat3(&spot.properties.direction, DirectX::XMVector3Normalize(DirectX::XMVectorSet(6, 0, 5, 0)));
    world.sections[1].casts_shadows = true;
    frame.gpu_frustum_culling = false;
    frame.gpu_occlusion_culling = false;
    auto const shadowed = compare();
    auto const ids = culled.capture_surface_ids().pixels;
    auto const spot_counts = culled.capture_shadow_culling_counts();
    ASSERT_FALSE(spot_counts.empty());
    EXPECT_EQ(spot_counts.back(), std::vector<unsigned>{1U});
    world.sections[1].casts_shadows = false;
    require_receiver_shadow(compare(), shadowed, ids, "Culled off-camera spot shadow");
}

TEST(RendererShadowPages, BudgetOrdersByAgeAcrossAtlasRepacking) {
    using namespace renderer;
    std::array<LocalShadowOwner, 4> owners{{{14, 0}, {11, 0}, {13, 0}, {12, 0}}};
    LocalShadowScheduler            scheduler;
    LocalShadowPageStats            stats;
    for (unsigned frame = 0; frame < 12; ++frame) {
        SCOPED_TRACE(frame);
        // All lights change every frame. Even a camera cut on every frame
        // must leave one unit for progression through the local projections.
        scheduler.prepare(owners, {}, 5, 1, stats);
        auto const requests = scheduler.requests();
        ASSERT_EQ(requests.size(), 4U);
        EXPECT_EQ(requests.front().light, 11U + frame % 4U);
        EXPECT_EQ(requests.front().source, LocalShadowSource::Updated);
        EXPECT_EQ(stats.over_budget_views, 5U);
        EXPECT_EQ(stats.selected_views, 1U);
        EXPECT_EQ(stats.missing_views, 3U);
        EXPECT_LE(stats.max_deferred_frames, 3U);
        auto const sequence = std::vector<LocalShadowRequest>(requests.begin(), requests.end());
        scheduler.prepare(owners, {}, 5, 1, stats);
        EXPECT_TRUE(std::ranges::equal(sequence, scheduler.requests()));
        scheduler.finish();
        std::ranges::rotate(owners, owners.begin() + 1);
    }

    scheduler.prepare(owners, {}, 1, 0, stats);
    EXPECT_EQ(stats.selected_views, 4U);
    EXPECT_EQ(stats.deferred_views + stats.over_budget_views, 0U);
    EXPECT_EQ(scheduler.coverage(), LocalShadowCoverage{});
    scheduler.finish();
    std::array<std::uint64_t, 4> clean{};
    scheduler.prepare(owners, clean, 0, 1, stats);
    EXPECT_TRUE(scheduler.requests().empty());
    EXPECT_EQ(stats.requested_views, 0U);
    EXPECT_EQ(stats.selected_views, 0U);
}

TEST(RendererShadowPages, DeferredCoverageMarksAllMissingViews) {
    using namespace renderer;
    std::vector<LocalShadowOwner> owners(LocalShadowMaps::max_layers);
    for (unsigned i = 0; i < owners.size(); ++i) {
        owners[i] = {1U + i / 6U, i % 6U};
    }
    LocalShadowScheduler scheduler;
    LocalShadowPageStats stats;
    scheduler.prepare(owners, {}, 1, 3, stats);
    EXPECT_EQ(stats.requested_views, LocalShadowMaps::max_layers);
    EXPECT_EQ(stats.selected_views, 2U);
    EXPECT_EQ(stats.missing_views, stats.deferred_views);
    EXPECT_EQ(stats.over_budget_views, 0U);
    auto const& coverage = scheduler.coverage();
    for (auto const& request : scheduler.requests()) {
        auto const word = request.slice / 32U;
        auto const bit = 1U << (request.slice % 32U);
        EXPECT_EQ((coverage.deferred[word] & bit) != 0, request.source == LocalShadowSource::Missing);
    }
    EXPECT_EQ(coverage.deferred.back(), 0xffffffffU);
}

TEST(RendererLightVisibilityHardware, BudgetedCasterEditsConvergeToCompleteRefresh) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         full(device, test::shader_assets(), resources), budgeted(device, test::shader_assets(), resources);
    full.resize(width, height);
    budgeted.resize(width, height);
    auto world = cascade_world();
    for (unsigned id : {42U, 40U, 41U}) {
        scene::EvaluatedLight light;
        light.entity = id;
        light.kind = scene::LightKind::Spot;
        light.properties.direction = {0, -1, 0};
        light.properties.inner_degrees = 35;
        light.properties.outer_degrees = 55;
        light.position = {0, 5, 1};
        light.properties.intensity = 100;
        light.properties.range = 15;
        light.properties.shadows = true;
        world.lights.push_back(light);
    }
    FrameOptions frame{.technique = Technique::Filtered, .ambient_occlusion = false};
    auto const   control = frame;
    frame.shadow_update_budget = 1;
    auto const settle = [&] {
        test::publish(full, world, false);
        full.draw(world.camera, control);
        for (unsigned step = 0; step < 3 && budgeted.local_shadow_pages().deferred_views; ++step) {
            budgeted.draw(world.camera, frame);
        }
        EXPECT_EQ(budgeted.local_shadow_pages().deferred_views, 0U);
        require_same_radiance(budgeted.capture_linear(), full.capture_linear(), "Budgeted local updates versus complete refresh");
        budgeted.draw(world.camera, frame);
        EXPECT_TRUE(budgeted.local_shadow_schedule().empty());
        EXPECT_EQ(budgeted.frame_plan().dirty_shadow_views, 0U);
    };
    test::publish(budgeted, world, false);
    budgeted.draw(world.camera, frame);
    ASSERT_EQ(budgeted.local_shadow_pages().directional_views, 1U + directional_cascade_count);
    EXPECT_EQ(budgeted.local_shadow_pages().over_budget_views, 1U + directional_cascade_count);
    ASSERT_EQ(budgeted.local_shadow_schedule().size(), 3U);
    EXPECT_EQ(budgeted.local_shadow_schedule().front().light, 40U);
    EXPECT_EQ(budgeted.local_shadow_schedule().front().slice, 1U);
    settle();

    // Same projections and GPU light bytes, different owners in the atlas.
    std::swap(world.lights[1], world.lights[2]);
    test::publish(budgeted, world, false);
    budgeted.draw(world.camera, frame);
    ASSERT_EQ(budgeted.local_shadow_schedule().size(), 3U);
    EXPECT_EQ(budgeted.local_shadow_schedule().front().slice, 0U);
    EXPECT_EQ(budgeted.local_shadow_schedule().front().light, 40U);
    settle();

    auto       lights = build_lights(world);
    auto const projections = plan_local_shadow_matrices(std::span(lights).subspan(1), 3);
    ASSERT_EQ(projections.size(), 3U);
    for (unsigned i = 0; i < 6; ++i) {
        SCOPED_TRACE(i);
        auto&      caster = world.sections.back();
        auto const old_bounds = test::bounds(caster);
        test::set_translation(caster, {i % 2 ? 1.6F : -1.6F, .65F, 1});
        auto const moved = test::bounds(caster);
        auto const dirty =
            LocalShadowMaps::caster_pages(projections.front(), old_bounds) | LocalShadowMaps::caster_pages(projections.front(), moved);
        test::publish(budgeted, world, false);
        budgeted.draw(world.camera, frame);
        auto const requests = budgeted.local_shadow_schedule();
        ASSERT_EQ(requests.size(), 3U);
        EXPECT_EQ(requests.front().light, 40U + i % 3U);
        EXPECT_EQ(budgeted.local_shadow_pages().selected_views, 1U);
        EXPECT_LE(budgeted.local_shadow_pages().max_deferred_frames, 2U);
        EXPECT_EQ(budgeted.frame_plan().dirty_shadow_views, budgeted.local_shadow_pages().directional_views + 1U);
        for (auto const& request : requests) {
            EXPECT_EQ(request.page_mask & dirty, dirty);
            EXPECT_NE(request.page_mask, LocalShadowMaps::all_pages);
        }
    }
    settle();
    world.camera.position.z += 2.F;
    budgeted.draw(world.camera, frame);
    EXPECT_GT(budgeted.local_shadow_pages().directional_views, 0U);
    EXPECT_EQ(budgeted.local_shadow_pages().requested_views, 0U);
    settle();

    // Reproject all three lights every frame. Unavailable rays leave no
    // valid substitute, so the first frame must never include stale maps.
    for (auto limit : {1U, 2U}) {
        frame.shadow_update_budget = limit;
        unsigned selected = 0, missing = 0, worst_delay = 0;
        double   limited_ms = 0, full_ms = 0;
        unsigned measured = 0;
        for (unsigned step = 0; step < 6U; ++step) {
            for (std::size_t index = 1; index < world.lights.size(); ++index) {
                world.lights[index].position.x = (static_cast<float>(index) - 2.F) * .5F + (step % 2U == 0 ? -.35F : .35F);
            }
            test::publish(full, world, false);
            test::publish(budgeted, world, false);
            full.draw(world.camera, control);
            budgeted.draw(world.camera, frame);
            auto const& work = budgeted.local_shadow_pages();
            EXPECT_EQ(work.directional_views, 0U);
            EXPECT_EQ(work.requested_views, 3U);
            EXPECT_EQ(work.selected_views, limit);
            EXPECT_EQ(work.missing_views, 3U - limit);
            EXPECT_LE(work.max_deferred_frames, 3U / limit);
            for (auto const& request : budgeted.local_shadow_schedule()) {
                EXPECT_EQ(request.page_mask, LocalShadowMaps::all_pages);
                EXPECT_TRUE(request.source == LocalShadowSource::Updated || request.source == LocalShadowSource::Missing);
            }
            selected += work.selected_views;
            missing += work.missing_views;
            worst_delay = std::max(worst_delay, work.max_deferred_frames);
            auto const updated = budgeted.latest_completed_frame(), all = full.latest_completed_frame();
            if (updated && all && updated->timings.measured(Stage::LocalShadows) && all->timings.measured(Stage::LocalShadows)) {
                limited_ms += updated->timings.stage(Stage::LocalShadows);
                full_ms += all->timings.stage(Stage::LocalShadows);
                ++measured;
            }
        }
        settle();
        std::cout << "Moving spotlights views/frame=" << limit << " selected=" << selected << " missing=" << missing
                  << " max_delay=" << worst_delay << " measured=" << measured << " shadow_ms_total=" << limited_ms
                  << " full_ms_total=" << full_ms << '\n';
    }
}

TEST(RendererLightVisibilityHardware, DeferredOffCameraCasterReportsMissingCoverage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.vertical_fov_degrees = 32.F;
    world.environment.strength = 0;
    world.lights.clear();
    auto receiver = test::section(1);
    test::set_scale(receiver, {6.F, 5.F, .1F});
    receiver.casts_shadows = false;
    auto blocker = test::section(2);
    test::set_translation(blocker, {-3.3F, 0, -2.75F});
    test::set_scale(blocker, {.7F, 1.F, .35F});
    world.sections = {receiver, blocker};
    scene::EvaluatedLight spot;
    spot.entity = 40;
    spot.kind = scene::LightKind::Spot;
    spot.position = {-6, 0, -5};
    spot.properties.intensity = 0;
    spot.properties.shadows = true;
    spot.properties.inner_degrees = 22;
    spot.properties.outer_degrees = 36;
    spot.properties.range = 18;
    DirectX::XMStoreFloat3(&spot.properties.direction, DirectX::XMVector3Normalize(DirectX::XMVectorSet(6, 0, 5, 0)));
    world.lights.push_back(spot);
    spot.entity = 41;
    spot.properties.intensity = 350;
    world.lights.push_back(spot);

    FrameOptions frame{.technique = Technique::Filtered, .ambient_occlusion = false};
    frame.shadow_update_budget = 1;
    frame.shadow_receiver = ShadowReceiverRequest{width / 2, height / 2, 2};
    test::publish(viewer, world, false);
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.local_shadow_pages().missing_views, 1U);
    ASSERT_EQ(viewer.local_shadow_schedule().size(), 2U);
    EXPECT_EQ(viewer.local_shadow_schedule().back().source, LocalShadowSource::Missing);
    auto const denied = viewer.shadow_receiver(*frame.shadow_receiver);
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->source, ReceiverSource::Suppressed);
    EXPECT_EQ(denied->light_entity, 41U);
    EXPECT_TRUE(denied->sample.flags & DeferredMap);
    EXPECT_FALSE(denied->caster);
    EXPECT_EQ(radiance_sum(viewer.capture_linear()), 0.) << "An invalid projection cannot leak untested direct lighting";
    viewer.draw(world.camera, frame);
    auto const completed = viewer.capture_linear();
    ASSERT_GT(radiance_sum(completed), 1.);

    // Publishing a ray scene cannot change map ownership. Even with an
    // available ray backend the deferred view stays suppressed until refreshed.
    std::ranges::reverse(world.lights);
    frame.shadow_receiver->light = 1U;
    test::publish(viewer, world, true);
    viewer.draw(world.camera, frame);
    auto const deferred = viewer.shadow_receiver(*frame.shadow_receiver);
    ASSERT_TRUE(deferred);
    EXPECT_EQ(deferred->source, ReceiverSource::Suppressed);
    EXPECT_EQ(deferred->light_entity, 41U);
    EXPECT_TRUE(deferred->sample.flags & DeferredMap);
    EXPECT_FALSE(deferred->caster);
    ASSERT_EQ(viewer.local_shadow_pages().missing_views, 1U);
    ASSERT_EQ(viewer.local_shadow_schedule().size(), 2U);
    EXPECT_EQ(viewer.local_shadow_schedule().back().source, LocalShadowSource::Missing);
    EXPECT_EQ(viewer.local_shadow_schedule().back().slice, 0U);
    auto const ids = viewer.capture_surface_ids().pixels;
    EXPECT_EQ(std::ranges::count(ids, scene::EntityId{2}), 0);
    frame.shadow_receiver.reset();
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.local_shadow_schedule().size(), 1U);
    EXPECT_EQ(viewer.local_shadow_schedule().front().slice, 0U);
    EXPECT_EQ(viewer.local_shadow_pages().deferred_views, 0U);
    require_same_radiance(viewer.capture_linear(), completed, "Recovered off-camera map versus initial settled lighting");
    auto control = frame;
    control.technique = Technique::RayTraced;
    viewer.draw(world.camera, control);
    auto const ray = viewer.capture_linear();
    EXPECT_EQ(viewer.local_shadow_pages().requested_views, 0U);
    EXPECT_TRUE(viewer.local_shadow_schedule().empty());
    control.technique = Technique::Off;
    viewer.draw(world.camera, control);
    require_receiver_shadow(viewer.capture_linear(), ray, ids, "Ray-traced off-camera caster");
}

TEST(RendererLightVisibilityHardware, LocalShadowPageCache) {
    using namespace renderer;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps) {
        GTEST_SKIP() << "Local shadow cost comparison requires direct queue GPU timestamps.";
    }
    auto     resources = std::make_shared<RenderResources>(device);
    Renderer full(device, test::shader_assets(), resources), paged(device, test::shader_assets(), resources);
    auto     world = cascade_world();
    world.lights.clear();
    scene::EvaluatedLight light;
    light.entity = 40;
    light.position = {-2, 4, -1};
    light.properties.intensity = 120;
    light.properties.range = 15;
    light.properties.shadows = true;
    world.lights.push_back(light);
    light.entity = 41;
    light.kind = scene::LightKind::Spot;
    light.properties.direction = {0, -1, 0};
    light.properties.inner_degrees = 35;
    light.properties.outer_degrees = 55;
    light.position = {2, 5, 1};
    world.lights.push_back(light);
    FrameOptions frame{.technique = Technique::Filtered, .ambient_occlusion = false};
    auto const   draw = [&](Renderer& view, bool isolate_local) {
        frame.paged_local_shadows = &view == &paged;
        test::publish(view, world, false);
        if (isolate_local) {
            // Caster edits also dirty directional depth. Populate it separately so
            // the next Shadow interval measures only the local atlas update.
            auto depth = frame;
            depth.output = Output::ShadowMap;
            view.draw(world.camera, depth);
            require(!view.frame_plan().executes(Stage::LocalShadows), "Directional preparation consumed local invalidation.");
        }
        view.draw(world.camera, frame);
    };
    auto const compare = [&](bool isolate_local = false, bool paged_first = false) {
        draw(paged_first ? paged : full, isolate_local);
        draw(paged_first ? full : paged, isolate_local);
        auto const control = full.capture_linear();
        auto const cached = paged.capture_linear();
        require_same_radiance(cached, control, "Local page update versus full shadow maps");
        return cached;
    };
    full.resize(width, height);
    paged.resize(width, height);
    compare();
    auto const         resident = paged.local_shadow_pages().resident_pages;
    constexpr unsigned slices = 7; // Six point faces and one spot.
    ASSERT_EQ(resident, slices * LocalShadowMaps::pages_per_slice);
    ASSERT_EQ(full.local_shadow_pages().resident_pages, resident);
    EXPECT_EQ(full.local_shadow_pages().mask_bytes, 0U);
    EXPECT_GE(paged.local_shadow_pages().mask_bytes, slices * sizeof(std::uint64_t));
    EXPECT_EQ(paged.local_shadow_pages().updated_pages, resident);
    EXPECT_EQ(paged.frame_plan().gpu_shadow_views, paged.frame_plan().dirty_shadow_views);
    EXPECT_EQ(paged.capture_shadow_culling_counts().size(), paged.frame_plan().gpu_shadow_views);
    compare();
    EXPECT_EQ(paged.local_shadow_pages().updated_pages, 0U);
    EXPECT_EQ(paged.local_shadow_pages().draw_regions, 0U);
    EXPECT_FALSE(full.frame_plan().executes(Stage::LocalShadows));
    EXPECT_FALSE(paged.frame_plan().executes(Stage::LocalShadows));
    EXPECT_FALSE(paged.frame_plan().executes(Stage::ShadowCulling));
    EXPECT_TRUE(paged.capture_shadow_culling_counts().empty());

    auto const local_ms = [&](Renderer const& view) {
        auto const completed = view.latest_completed_frame();
        require(completed && completed->frame_id == view.last_recorded_frame_id(), "Expected the current completed shadow frame.");
        auto const& plan = completed->plan;
        require(plan.effective.paged_local_shadows == (&view == &paged) && plan.visibility.effective == FrameProvider::FilteredShadows &&
                    includes(plan.pass(Stage::Lighting).reads, FrameProduct::LocalShadows),
                "Expected filtered lighting using the requested local maps.");
        require(plan.pass(Stage::LocalShadows).writes == FrameProduct::LocalShadows && completed->timings.measured(Stage::LocalShadows),
                "Expected a measured, local-only shadow pass.");
        require(plan.executes(Stage::ShadowCulling) && completed->timings.measured(Stage::ShadowCulling) && plan.gpu_shadow_views > 0 &&
                    plan.gpu_shadow_views == plan.dirty_shadow_views,
                "Local-only updates must compact all and only the dirty views.");
        return completed->timings.stage(Stage::LocalShadows) + completed->timings.stage(Stage::ShadowCulling);
    };
    // Warm up the split pass sequence, then repeat the same sweep with
    // reversed submission order for each position on its second visit.
    constexpr std::array positions{-1.1F, -.5F, .1F, .7F, 1.3F};
    test::set_translation(world.sections.back(), {positions.back(), .65F, 1});
    compare(true);
    std::array<double, 2 * positions.size()> full_ms{}, paged_ms{};
    unsigned                                 updates = 0, full_regions = 0, paged_regions = 0;
    for (unsigned index = 0; index < full_ms.size(); ++index) {
        SCOPED_TRACE(index);
        test::set_translation(world.sections.back(), {positions[index % positions.size()], .65F, 1});
        compare(true, index % 2 != 0);
        ASSERT_GT(paged.local_shadow_pages().updated_pages, 0U);
        ASSERT_LT(paged.local_shadow_pages().updated_pages, resident);
        ASSERT_EQ(full.local_shadow_pages().updated_pages, resident);
        ASSERT_EQ(full.local_shadow_pages().draw_regions, slices);
        ASSERT_GT(paged.local_shadow_pages().draw_regions, 0U);
        full_ms[index] = local_ms(full);
        paged_ms[index] = local_ms(paged);
        updates += paged.local_shadow_pages().updated_pages;
        full_regions += full.local_shadow_pages().draw_regions;
        paged_regions += paged.local_shadow_pages().draw_regions;
    }
    auto const median = [](auto samples) {
        std::ranges::sort(samples);
        return (samples[(samples.size() - 1) / 2] + samples[samples.size() / 2]) * .5;
    };
    std::cout << "Moving caster, " << full_ms.size() << " pairs, median culling and local shadow GPU ms (full/paged) " << median(full_ms)
              << "/" << median(paged_ms) << ", total refreshed pages " << resident * full_ms.size() << "/" << updates << ", draw regions "
              << full_regions << "/" << paged_regions << ", logical D32 bytes per atlas "
              << resident * LocalShadowMaps::page_extent * LocalShadowMaps::page_extent * sizeof(float) << ", CPU mask capacity bytes "
              << full.local_shadow_pages().mask_bytes << "/" << paged.local_shadow_pages().mask_bytes << ".\n";

    // Multiple changes may accumulate before the next map consumer.
    test::set_translation(world.sections.back(), {-2, .65F, 1});
    test::publish(paged, world, false);
    test::set_translation(world.sections.back(), {0, .65F, 1});
    auto const shadowed = compare();
    auto const ids = paged.capture_surface_ids().pixels;
    world.sections.back().casts_shadows = false;
    auto const lit = compare();
    require_receiver_shadow(lit, shadowed, ids, "Cached moving caster");
    world.sections.back().casts_shadows = true;
    compare();
    world.lights.front().position.z += 1;
    compare();
    EXPECT_EQ(paged.local_shadow_pages().updated_pages, resident);
    std::ranges::reverse(world.lights);
    compare();
    EXPECT_EQ(paged.local_shadow_pages().updated_pages, resident);
    // More than 64 old/new footprints exhaust the bounded world journal.
    // The local atlas can still reject unrelated faces and match a full redraw.
    auto const first = world.sections.size();
    for (unsigned i = 0; i < 40; ++i) {
        auto caster = world.sections.back();
        caster.id = 1000U + i;
        test::set_translation(caster, {-1.F + .04F * i, .65F, 1.F});
        world.sections.push_back(std::move(caster));
    }
    compare();
    for (unsigned i = 0; i < 40; ++i)
        test::set_translation(world.sections[first + i], {-.8F + .04F * i, .65F, 1.F});
    compare();
    EXPECT_GT(paged.local_shadow_pages().updated_pages, 0U);
    EXPECT_LT(paged.local_shadow_pages().updated_pages, resident);
    EXPECT_LE(paged.local_shadow_pages().draw_regions, slices);
    world.sections.resize(first);
    // Replay an animated caster against a full redraw. Paging stays off,
    // so only whole untouched slices may be reused, even as a light moves.
    auto layout = std::make_shared<scene::AnimationLayout>();
    layout->dynamic_sections.push_back(first - 1);
    auto const compare_animation = [&] {
        draw(full, false);
        auto animated = world;
        animated.animation_layout = layout;
        test::publish(paged, std::move(animated), false);
        paged.draw(world.camera, frame);
        require_same_radiance(paged.capture_linear(), full.capture_linear(), "Animated local slice reuse versus full redraw");
    };
    compare_animation();
    test::set_translation(world.sections.back(), {.5F, .65F, 1.F});
    compare_animation();
    EXPECT_GT(paged.local_shadow_pages().updated_pages, 0U);
    EXPECT_LT(paged.local_shadow_pages().updated_pages, resident);
    EXPECT_EQ(paged.local_shadow_pages().updated_pages, paged.local_shadow_pages().draw_regions * LocalShadowMaps::pages_per_slice);
    world.lights.front().position.z += .5F;
    compare_animation();
    EXPECT_EQ(paged.local_shadow_pages().updated_pages, LocalShadowMaps::pages_per_slice);
    world.sections.pop_back();
    compare();
}

TEST(RendererLightVisibilityHardware, ShadowReceiverExplainsActualVisibility) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.environment.strength = 0;
    world.camera.position = {0, 0, -4.5F};
    world.camera.far_distance_m = 15.F;
    auto receiver = test::section(1, assets::PrimitiveKind::Plane);
    DirectX::XMStoreFloat4x4(&receiver.transform, DirectX::XMMatrixScaling(6, 1, 6) * DirectX::XMMatrixRotationX(-DirectX::XM_PIDIV2));
    receiver.primitive = 11;
    receiver.casts_shadows = false;
    auto blocker = test::section(2, assets::PrimitiveKind::Plane);
    DirectX::XMStoreFloat4x4(&blocker.transform, DirectX::XMMatrixScaling(1.5F, 1, 1.5F) * DirectX::XMMatrixRotationX(-DirectX::XM_PIDIV2));
    test::set_translation(blocker, {1.5F, 0, -1});
    blocker.primitive = 22;
    blocker.material.double_sided = true;
    world.sections = {receiver, blocker};

    for (bool local : {false, true}) {
        SCOPED_TRACE(local);
        auto& light = world.lights.front();
        light.entity = local ? 31 : 30;
        light.kind = local ? scene::LightKind::Point : scene::LightKind::Directional;
        light.position = {3, 0, -2};
        DirectX::XMStoreFloat3(&light.properties.direction, DirectX::XMVector3Normalize(DirectX::XMVectorSet(3, 0, -2, 0)));
        light.properties.intensity = local ? 150.F : 12.F;
        light.properties.shadows = true;
        light.properties.range = 15.F;
        world.sections[1] = blocker;
        world.excluded_cells.clear();
        test::publish(viewer, world, true);
        ShadowReceiverRequest const request{width / 2, height / 2, local ? 1U : 0U};
        FrameOptions                frame{.ambient_occlusion = false};
        auto const                  draw = [&](Technique technique) {
            frame.technique = technique;
            frame.shadow_receiver.reset();
            viewer.draw(world.camera, frame);
            auto const normal = viewer.capture_linear();
            EXPECT_FALSE(viewer.latest_completed_frame()->shadow_receiver);
            EXPECT_FALSE(viewer.shadow_receiver(request));
            frame.shadow_receiver = request;
            viewer.draw(world.camera, frame);
            require_same_radiance(viewer.capture_linear(), normal, "Receiver instrumentation must preserve shading");
            auto const result = viewer.shadow_receiver(request);
            require(result && result->receiver, "Expected exactly one completed matching receiver.");
            EXPECT_EQ(result->receiver->entity, 1U);
            EXPECT_EQ(result->receiver->primitive, 11U);
            EXPECT_EQ(result->light_entity, light.entity);
            EXPECT_EQ(result->sample.selection, ReceiverSelection::Evaluated);
            EXPECT_FALSE(viewer.shadow_receiver({0, 0, request.light}));
            return *result;
        };
        auto const hit = draw(Technique::RayTraced);
        ASSERT_EQ(hit.source, ReceiverSource::Ray);
        ASSERT_TRUE(hit.caster);
        EXPECT_EQ(hit.caster->entity, 2U);
        EXPECT_EQ(hit.caster->primitive, 22U);
        EXPECT_EQ(hit.ray_result, ReceiverOcclusion::Blocked);
        EXPECT_FLOAT_EQ(hit.sample.visibility, 0.F);
        EXPECT_FLOAT_EQ(hit.sample.ray_weight, 1.F);
        if (local) {
            EXPECT_NEAR(hit.sample.maximum_m, std::sqrt(13.F), .02F);
        } else {
            EXPECT_GT(hit.sample.maximum_m, 1e30F);
        }
        auto const map = draw(Technique::Hard);
        EXPECT_EQ(map.source, ReceiverSource::Map);
        EXPECT_FALSE(map.caster);
        EXPECT_EQ(map.ray_result, ReceiverOcclusion::Unknown);
        EXPECT_LT(map.sample.region, local ? 6U : 4U);
        EXPECT_NEAR(map.sample.visibility, 0.F, .001F);
        EXPECT_FLOAT_EQ(map.sample.ray_weight, 0.F);
        EXPECT_EQ(map.sample.comparison.w, local ? 0.F : 1.F);
        EXPECT_EQ(hit.sample.comparison.w, 0.F);
        if (!local) {
            EXPECT_GT(map.sample.comparison.y, map.sample.comparison.z);
            EXPECT_LT(map.sample.bias_m.z, 0.F);
            EXPECT_NEAR(map.sample.geometric.z, -1.F, .001F);
            auto const filtered = draw(Technique::Filtered);
            EXPECT_EQ(filtered.sample.comparison.w, 0.F);
        }

        // A front layer wins the composite ID. It must neither overwrite
        // the opaque lighting probe nor disappear on a diagnostic draw.
        auto pane = receiver;
        pane.id = 3;
        pane.primitive = 33;
        pane.material.alpha_blend = pane.material.unlit = true;
        pane.material.opacity = .5F;
        pane.material.base_color = {1, 0, 0};
        test::set_translation(pane, {0, 0, -2});
        pane.bounds = test::bounds(pane);
        world.sections.push_back(pane);
        test::publish(viewer, world, true);
        auto const layered = draw(Technique::RayTraced);
        ASSERT_TRUE(viewer.frame_plan().executes(Stage::ViewLayers));
        auto const pane_pixel = request.y * width + request.x;
        EXPECT_EQ(viewer.capture_surface_ids().pixels.at(pane_pixel), pane.id);
        EXPECT_GE(viewer.capture_linear().pixels.at(pane_pixel * 4U), .499F);
        EXPECT_EQ(layered.sample.receiver_count, 1U);
        EXPECT_EQ(layered.source, ReceiverSource::Ray);
        EXPECT_EQ(layered.ray_result, ReceiverOcclusion::Blocked);
        ASSERT_TRUE(layered.caster);
        EXPECT_EQ(layered.caster->entity, blocker.id);
        EXPECT_EQ(draw(Technique::Hard).source, ReceiverSource::Map);
        EXPECT_EQ(viewer.capture_surface_ids().pixels.at(pane_pixel), pane.id);
        world.sections.pop_back();

        world.sections[1].material.alpha_cutoff = .5F;
        world.sections[1].material.opacity = .25F;
        test::publish(viewer, world, true);
        EXPECT_FALSE(viewer.shadow_receiver(request)) << "The edited publication has no matching GPU sample";
        auto const clear = draw(Technique::RayTraced);
        EXPECT_EQ(clear.ray_result, ReceiverOcclusion::Clear);
        EXPECT_FLOAT_EQ(clear.sample.visibility, 1.F);
        EXPECT_FALSE(clear.caster);
        EXPECT_NEAR(draw(Technique::Filtered).sample.visibility, 1.F, .001F);
        auto const complete = viewer.world_revision();
        world.excluded_cells.push_back(90);
        test::publish(viewer, world, true);
        auto const incomplete = viewer.world_revision();
        EXPECT_NE(incomplete, complete);
        EXPECT_TRUE(viewer.world_changes().since(complete, scene::ChangeConsumer::ShadowCasters).full);
        EXPECT_TRUE(viewer.world_changes().since(complete, scene::ChangeConsumer::Probes).full);
        auto const unknown = draw(Technique::RayTraced);
        EXPECT_FALSE(unknown.complete_geometry);
        EXPECT_EQ(unknown.ray_result, ReceiverOcclusion::Incomplete);
        EXPECT_FALSE(unknown.caster);
        world.excluded_cells.clear();
        test::publish(viewer, world, true);
        EXPECT_NE(viewer.world_revision(), incomplete);
        EXPECT_TRUE(viewer.world_changes().since(complete, scene::ChangeConsumer::ShadowCasters).full);
        EXPECT_EQ(draw(Technique::RayTraced).ray_result, ReceiverOcclusion::Clear);
        world.excluded_cells.push_back(90);
        world.sections[1].material.opacity = .75F;
        test::publish(viewer, world, true);
        auto const witness = draw(Technique::RayTraced);
        EXPECT_FALSE(witness.complete_geometry);
        EXPECT_EQ(witness.ray_result, ReceiverOcclusion::Blocked);
        EXPECT_TRUE(witness.caster);

        frame.shadow_receiver = {width, 0, request.light};
        EXPECT_EQ(viewer.poll_pipelines(world.camera, frame).state, PipelinePreparation::State::Failed);
        frame.shadow_receiver = {0, 0, local ? 0U : 1U};
        EXPECT_EQ(viewer.poll_pipelines(world.camera, frame).state, PipelinePreparation::State::Failed);

        if (!local) {
            continue;
        }
        // A mask edit must update the cached point shadow even when the
        // caster has no camera row and the receiver draws a reduced page.
        world.excluded_cells.clear();
        auto& surface = world.sections[0];
        surface.mesh = scene::geometry_fixture("geo-relief").sections.front().mesh;
        DirectX::XMStoreFloat4x4(&surface.transform, DirectX::XMMatrixIdentity());
        surface.bounds = test::bounds(surface);
        surface.casts_shadows = true;
        surface.readers.caster = false; // Keep exact ray geometry without self-shadowing the map.
        surface.material.double_sided = true;
        auto& mask = world.sections[1];
        mask.readers.camera = false;
        mask.material.alpha_cutoff = .5F;
        mask.bounds = test::bounds(mask);
        world.bounds = surface.bounds;
        world.bounds.min.z = mask.bounds.min.z;
        frame.shadow_receiver = request;
        frame.technique = Technique::Hard;
        frame.diffuse_indirect = scene::DiffuseIndirect::Off;
        frame.specular_indirect = scene::SpecularIndirect::Off;
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
        frame.static_mesh_lod_error_pixels = .001F;
        frame.mesh_page_budget_kib = 1;
        frame.recover_mesh_detail = false;
        frame.paged_local_shadows = true;
        std::array requests{frame, frame};
        requests.back().technique = Technique::RayTraced;
        auto const check_mask = [&](bool closed) {
            mask.material.opacity = closed ? .75F : .25F;
            viewer.set_capture_world(world, requests);
            viewer.draw(world.camera, frame);
            ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry && viewer.frame_plan().executes(Stage::LocalShadows));
            ASSERT_TRUE(viewer.frame_plan().effective.paged_local_shadows);
            ASSERT_GT(viewer.local_shadow_pages().updated_pages, 0U);
            auto const sample = viewer.shadow_receiver(request);
            ASSERT_TRUE(sample && sample->receiver);
            EXPECT_EQ(sample->receiver->entity, surface.id);
            EXPECT_EQ(sample->source, ReceiverSource::Map);
            EXPECT_FLOAT_EQ(sample->sample.visibility, closed ? 0.F : 1.F);
            // Start in front of every relief vertex. At z=-1 the segment
            // crosses the mask at x=1.4, well inside [0.75, 2.25].
            auto const segment = viewer.trace_shadow_segment({0, 0, -.125F}, light.position);
            EXPECT_EQ(segment.status, closed ? ShadowSegmentStatus::Blocked : ShadowSegmentStatus::Clear);
            if (closed) {
                EXPECT_EQ(segment.entity, mask.id);
            }
            // The first face of relief cell (64,64) remains independently
            // addressable by rays even though the camera has no exact face.
            auto const exact = viewer.trace_shadow_segment({.03125F, .015625F, -.2F}, {.03125F, .015625F, .2F});
            ASSERT_EQ(exact.status, ShadowSegmentStatus::Blocked);
            EXPECT_EQ(exact.entity, surface.id);
            EXPECT_EQ(exact.source_triangle, 2U * (64 * 128 + 64));
        };
        ASSERT_NO_FATAL_FAILURE(check_mask(false));
        constexpr unsigned pixel = height / 2 * width + width / 2;
        auto const         lit = viewer.capture_linear().pixels.at(pixel * 4);
        auto const         depth = viewer.capture_visibility().depth;
        auto const         hits = viewer.capture_source_hits();
        auto const&        center = hits.at(pixel);
        ASSERT_EQ(center.entity, surface.id);
        ASSERT_EQ(center.triangle, ~0U);
        ASSERT_GT(viewer.mesh_lods().paging.unmet_pages, 0U);
        viewer.draw(world.camera, frame);
        ASSERT_EQ(viewer.local_shadow_pages().updated_pages, 0U);
        ASSERT_NO_FATAL_FAILURE(check_mask(true));
        EXPECT_LT(viewer.local_shadow_pages().updated_pages, viewer.local_shadow_pages().resident_pages);
        EXPECT_EQ(viewer.capture_visibility().depth, depth);
        EXPECT_EQ(viewer.capture_source_hits(), hits);
        auto const shadowed = viewer.capture_linear();
        EXPECT_GT(lit, shadowed.pixels.at(pixel * 4) + .001F);

        Renderer fresh(device, test::shader_assets());
        fresh.resize(width, height);
        requests.front().paged_local_shadows = false;
        fresh.set_capture_world(world, requests);
        fresh.draw(world.camera, requests.front());
        ASSERT_FALSE(fresh.frame_plan().effective.paged_local_shadows);
        ASSERT_GT(fresh.local_shadow_pages().resident_pages, 0U);
        ASSERT_EQ(fresh.local_shadow_pages().updated_pages, fresh.local_shadow_pages().resident_pages);
        require_same_radiance(shadowed, fresh.capture_linear(), "Mask edit with a reduced camera receiver");
        viewer.draw(world.camera, requests.back());
        auto const traced = viewer.shadow_receiver(request);
        ASSERT_TRUE(traced && traced->source == ReceiverSource::Ray && traced->caster);
        EXPECT_EQ(traced->caster->entity, mask.id);
        EXPECT_EQ(traced->ray_result, ReceiverOcclusion::Blocked);
    }
}

TEST(RendererLightVisibilityGpu, DirectionalLightsPathReference) {
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.ambient_occlusion = false;
    frame.reference_bounces = frame.reference_samples = 1U;
    verify_multiple_directionals(frame);
}
