#include "render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace tajs;
constexpr unsigned width = 65;
constexpr unsigned height = 49;

void require(bool const condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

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
    require(actual.width == expected.width && actual.height == expected.height && actual.pixels.size() == expected.pixels.size(),
            "Compared lighting images must have identical dimensions.");
    for (std::size_t pixel = 0; pixel < actual.pixels.size(); pixel += 4U) {
        for (unsigned channel = 0; channel < 3U; ++channel) {
            float const left = actual.pixels[pixel + channel];
            float const right = expected.pixels[pixel + channel];
            float const tolerance = 0.00002F * std::max(1.0F, std::abs(right));
            if (!std::isfinite(left) || !std::isfinite(right) || std::abs(left - right) > tolerance) {
                throw std::runtime_error(std::string(context) + ": linear lighting differs at pixel " + std::to_string(pixel / 4U) +
                                         ", channel " + std::to_string(channel) + " (" + std::to_string(left) + " versus " +
                                         std::to_string(right) + ").");
            }
        }
    }
}

scene::RenderWorldSnapshot light_tree_world() {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.environment.strength = 0;
    world.sun.illuminance = 0;
    world.sun.shadows = false;
    auto receiver = test::section(1);
    test::set_scale(receiver, {4, 4, 0.2F});
    receiver.material.base_color = {0.6F, 0.5F, 0.4F};
    receiver.material.roughness = 0.7F;
    world.sections.push_back(receiver);

    scene::EvaluatedLocalLight near_light;
    near_light.entity = 42;
    near_light.position = {0, 0, -3};
    near_light.properties.intensity = 40;
    near_light.properties.range = 10;
    near_light.properties.shadows = false;
    world.local_lights.push_back(near_light);
    return world;
}

void verify_light_tree(renderer::Renderer& viewer) {
    auto const single = light_tree_world();
    auto       dark = single;
    dark.local_lights.clear();
    auto populated = dark;
    // The contributing emitter lies beyond the linear fallback's eight-row threshold.
    // Finite, disjoint ranges exercise subtree skips without involving shadow providers.
    for (unsigned index = 0; index < 24U; ++index) {
        scene::EvaluatedLocalLight distant;
        distant.entity = 1000U + index;
        float const sign = (index & 1U) == 0U ? 1.0F : -1.0F;
        distant.position = {sign * (80.0F + static_cast<float>(index) * 3.0F), static_cast<float>(index % 3U) * 8.0F, 20};
        distant.properties.range = 1;
        distant.properties.intensity = 1000;
        distant.properties.shadows = false;
        populated.local_lights.push_back(distant);
    }
    populated.local_lights.push_back(single.local_lights.front());
    auto reordered = populated;
    std::ranges::reverse(reordered.local_lights);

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
        frame.software_primary = mode.software_primary;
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
    world.sun.illuminance = 0;
    world.sun.shadows = false;
    auto receiver = test::section(1);
    test::set_scale(receiver, {6, 4, 0.1F});
    receiver.material.base_color = {0.6F, 0.5F, 0.4F};
    receiver.material.roughness = 0.7F;
    world.sections.push_back(receiver);

    scene::EvaluatedLocalLight light;
    light.entity = 42;
    light.position = {2.2F, 1.6F, -0.5F};
    light.properties.intensity = 40;
    light.properties.range = 10;
    light.properties.shadows = true;
    light.properties.direction = {-2.2F, -1.6F, 0.5F};
    light.properties.inner_degrees = 65;
    light.properties.outer_degrees = 70;
    world.local_lights.push_back(light);

    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    for (auto const kind : {scene::LightKind::Point, scene::LightKind::Spot}) {
        world.local_lights.front().kind = kind;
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
    world.sun.direction_to_light = {-0.7F, 1, -0.4F};
    world.sun.color = {1, 1, 1};
    world.sun.illuminance = 12;
    world.sun.shadows = true;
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
        fresh.draw(current.camera, frame);
        return fresh.capture_linear();
    };

    world.camera.position = {2.1F, 2.7F, -5};
    world.camera.yaw = -0.35F;
    world.camera.pitch = -0.32F;
    // Move only the view: camera-dependent depth must refresh without scene republication.
    warm.draw(world.camera, frame);
    require(warm.frame_plan().executes(renderer::Stage::Shadow), "Moving the camera must refresh changed directional cascades.");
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
    scene::EvaluatedLocalLight emitter;
    emitter.entity = 20;
    emitter.kind = scene::LightKind::Directional;
    emitter.properties.direction = world.sun.direction_to_light;
    emitter.properties.intensity = world.sun.illuminance;
    world.sun.illuminance = 0;
    world.sun.shadows = false;
    world.local_lights = {emitter};
    renderer::Renderer warm(device, shaders);
    warm.resize(width, height);
    for (bool software : {false, true}) {
        renderer::FrameOptions frame;
        frame.ambient_occlusion = false;
        frame.software_primary = software;
        for (auto kind : {scene::LightKind::Directional, scene::LightKind::Spot}) {
            auto& light = world.local_lights.front();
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
    world.sun.shadows = true;
    auto const shadowed = lighting_image(warm, world, frame);
    auto const ids = warm.capture_surface_ids().pixels;
    world.sun.shadows = false;
    auto const disabled = lighting_image(warm, world, frame);
    require(warm.capture_surface_ids().pixels == ids, "Toggling sun shadows must preserve every visible surface identity.");
    require_receiver_shadow(disabled, shadowed, ids, context);

    renderer::Renderer fresh(device, asset_directory);
    fresh.resize(width, height);
    require_same_radiance(disabled, lighting_image(fresh, world, frame), context + " warm versus fresh disabled sun shadows");
    world.sun.shadows = true;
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
    world.sun.shadows = false;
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
        for (auto technique :
             {renderer::Technique::Hard, renderer::Technique::Filtered, renderer::Technique::Soft, renderer::Technique::RayTraced}) {
            renderer::FrameOptions frame;
            frame.ambient_occlusion = false;
            frame.software_primary = software;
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
    backlit.sun.direction_to_light = {0.5F, 0.3F, 1};
    backlit.sun.color = {1, 1, 1};
    backlit.sun.illuminance = 12;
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
        frame.software_primary = software;
        frame.technique = renderer::Technique::RayTraced;
        verify_sun_shadow_case(device, asset_directory, warm, backlit, frame,
                               software ? "Software primary backlit transmission" : "Raster primary backlit transmission", false);
    }

    world.sun.illuminance = 0;
    world.sun.shadows = false;
    scene::EvaluatedLocalLight local;
    local.entity = 42;
    local.position = {-2, 3, -1};
    local.properties.intensity = 90;
    local.properties.range = 15;
    local.properties.shadows = true;
    world.local_lights.push_back(local);
    for (bool software : {false, true}) {
        for (auto technique : {renderer::Technique::Filtered, renderer::Technique::RayTraced}) {
            renderer::FrameOptions frame;
            frame.ambient_occlusion = false;
            frame.software_primary = software;
            frame.technique = technique;
            world.sun.shadows = false;
            world.local_lights.front().properties.shadows = true;
            auto const local_shadow = lighting_image(warm, world, frame);
            auto const ids = warm.capture_surface_ids().pixels;
            world.sun.shadows = true;
            require_same_radiance(lighting_image(warm, world, frame), local_shadow, "Sun flag must not alter local-light shadows");
            world.sun.shadows = false;
            world.local_lights.front().properties.shadows = false;
            auto const no_local_shadow = lighting_image(warm, world, frame);
            require_receiver_shadow(no_local_shadow, local_shadow, ids, "Independent local-light shadow flag");
        }
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        bool validate = false;
        bool debug_layer = false;
        for (int index = 2; index < argc; ++index) {
            std::wstring_view const option = argv[index];
            warp &= option != L"--hardware";
            validate |= option == L"--validate";
            debug_layer |= option == L"--debug-layer";
        }
        auto const       validation = validate      ? graphics::ValidationMode::Gpu
                                      : debug_layer ? graphics::ValidationMode::Api
                                                    : graphics::ValidationMode::Default;
        graphics::Device device(warp, validation);
        {
            renderer::Renderer viewer(device, argv[1]);
            viewer.resize(width, height);
            verify_light_tree(viewer);
            verify_unoccluded_local_receiver(viewer);
        }
        verify_directional_cascades(device, argv[1]);
        verify_sun_shadow_flag(device, argv[1]);
        verify_imported_light_boundaries(device, argv[1]);
        device.wait_idle();
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
