#include "tests/support/l3_probe.h"
#include "tests/support/mapped_reflection.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "engine/platform/pfm_image.h"

#include <array>
#include <cmath>
#include <format>
#include <iostream>
#include <numbers>

namespace {
using namespace tajs;
using namespace tajs::test::reflection;
using renderer::HemisphereCorrection;

// In the reference, +Z points out of the opening. The left wall runs
// from (-4,0) to (0,-3) in XZ. Reflect X for the right wall. Each wall
// has area 5 per unit length along Y, for an opening of area 8.
constexpr Direction  flat{0, 0, 1}, slope{.6, 0, .8}, grazing{.96, 0, .28};
constexpr double     area = 5. / 8;
constexpr std::array policies{HemisphereCorrection::Current, HemisphereCorrection::Tilt, HemisphereCorrection::ViewIndependent};
constexpr std::array widths{.25, .5};

Direction across(Direction w, double sign) { return {sign * w.x, w.y, w.z}; }

// The unclipped projected width in units of one period. Both the eye
// and light see an interval starting at the crest, so their intersection
// ends at the earlier cut. The adjacent periods lie below the exit plane.
double projected(Direction w) { return area * std::max(0., cosine(slope, w)) / w.z; }
double exposed(Direction w) {
    double const width = projected(w);
    return width > 0 ? std::min(1., 1 / width) : 0.;
}

double response(Direction n, Direction v, Direction l, double alpha, double length = 1.) {
    double const nv = cosine(n, v), nl = cosine(n, l);
    if (nv <= 0 || nl <= 0) {
        return 0.;
    }
    // Only the software guide replay uses a nonunit vector. Recover the
    // half angle in its unit frame. The transverse GGX denominator
    // scales by length squared before squaring again. Smith uses the
    // actual stored cosines. The ideal comparison always uses unit N.
    double const length2 = length * length;
    return nl * ggx_control(alpha, nv, nl, length * std::sqrt((1 + cosine(v, l)) / 2)).brdf / (length2 * length2);
}

double opening(Direction v, Direction l, double alpha) {
    double sum = 0;
    for (double sign : {1., -1.}) {
        auto const eye = across(v, sign), light = across(l, sign);
        sum += projected(eye) * std::min(exposed(eye), exposed(light)) * response(slope, eye, light, alpha);
    }
    return sum;
}

struct Pair {
    char const* name;
    Direction   view, light;
};
std::array const pairs{Pair{"normal", flat, flat},
                       Pair{"inside", flat, unit_xz(.8, .61)},
                       Pair{"outside", flat, unit_xz(.8, .59)},
                       Pair{"shadow", flat, grazing},
                       Pair{"masked", grazing, flat},
                       Pair{"correlated", grazing, grazing},
                       Pair{"opposed", grazing, across(grazing, -1)},
                       Pair{"mirror", slope, slope}};

TEST(RendererMappedGeometry, JointVisibility) {
    // At P(u)=(-4+4u,-3u) solve P+tW=(4s,-3+3s) against the opposite
    // segment. This does not use either projected width or interval.
    auto const clear = [](double u, Direction w) {
        if (3 * w.x + 4 * w.z <= 0) {
            return false;
        }
        double const det = 3 * w.x - 4 * w.z;
        if (det <= 0) {
            return true;
        }
        double const t = 24 * (1 - u) / det;
        double const s = (-4 + 4 * u + t * w.x) / 4;
        return s < 0 || s > 1;
    };
    constexpr unsigned cells = 8192;
    for (auto const& [name, v, l] : pairs) {
        SCOPED_TRACE(name);
        double total = 0;
        for (double sign : {1., -1.}) {
            auto const   eye = across(v, sign), light = across(l, sign);
            double const visible = exposed(eye), lit = exposed(light);
            total += projected(eye) * visible;
            unsigned eyes = 0, lights = 0, both = 0;
            for (unsigned i = 0; i < cells; ++i) {
                double const u = (i + .5) / cells;
                bool const   a = clear(u, eye), b = clear(u, light);
                eyes += a;
                lights += b;
                both += a && b;
            }
            EXPECT_NEAR(double(eyes) / cells, visible, 2. / cells);
            EXPECT_NEAR(double(lights) / cells, lit, 2. / cells);
            EXPECT_NEAR(double(both) / cells, std::min(visible, lit), 2. / cells);
        }
        EXPECT_NEAR(total, 1., 1e-9);
        for (double r : widths) {
            double const f = opening(v, l, r * r) / l.z;
            EXPECT_NEAR(f, opening(l, v, r * r) / v.z, 1e-9 * std::max(1., f));
        }
    }
    // A product of marginal fractions double-counts the same blocker.
    double const visible = exposed(grazing);
    EXPECT_NEAR(visible, .56, 1e-9);
    EXPECT_GT(visible - visible * visible, .2);
    EXPECT_NEAR(projected(grazing) * visible, 1., 1e-9);
    EXPECT_EQ(opening(grazing, across(grazing, -1), .25), 0.);
}

struct Energy {
    double                local{}, intercepted{}, escape{}, furnace{}, planar{};
    std::array<double, 3> mapped_power{}, mapped_furnace{};
};

// Keep incident direction V fixed for a power measurement. For the
// white environment keep the eye at V instead. A flat patch receives
// V.z units of power and projects W.z toward an observer at W.
// These two integrals need not agree for a mapped approximation.
Energy integrate(Direction v, double alpha, unsigned side) {
    using std::numbers::pi;
    Energy e;
    // Split azimuth about Y at both facet horizons and the opening.
    // The last band points down inside the groove and cannot escape.
    double const     cut = std::atan2(4., 3.);
    std::array const edges{-.5 * pi, -cut, cut, .5 * pi, pi - cut};
    for (double sign : {1., -1.}) {
        Direction const eye = across(v, sign);
        double const    aperture = projected(eye), visible = exposed(eye);
        for (unsigned band = 0; band + 1 < edges.size(); ++band) {
            double const span = edges[band + 1] - edges[band];
            for (unsigned i = 0; i < side; ++i) {
                double const    u = (i + .5) * pi / side;
                double const    a = edges[band] + span * (1 - std::cos(u)) * .5;
                double const    da = span * std::sin(u) * .5 * pi / side;
                Direction const axis{std::sin(a), 0, std::cos(a)};
                bool const      above = axis.z > 0;
                double const    escape = above ? std::min(visible, exposed(axis)) : 0.;
                for (unsigned j = 0; j < side; ++j) {
                    // Mirror the two halves in Y. Concentrate samples at Y=0
                    // to resolve the narrow GGX peak at grazing incidence.
                    double const    t = (j + .5) / side;
                    double const    rho = std::cos(.5 * pi * t * t);
                    double const    solid = 2 * da * rho * pi * t / side;
                    Direction const w{axis.x * rho, std::sin(.5 * pi * t * t), axis.z * rho};
                    double const    reflected = aperture * response(slope, eye, w, alpha) * solid;
                    e.local += visible * reflected;
                    e.intercepted += (visible - escape) * reflected;
                    if (!above) {
                        continue;
                    }
                    double const weight = solid * w.z / eye.z;
                    e.escape += projected(w) * escape * response(slope, w, eye, alpha) * weight;
                    e.furnace += escape * reflected;
                    if (sign > 0) {
                        e.planar += response(flat, w, eye, alpha) * weight;
                    }
                    for (unsigned k = 0; k < policies.size(); ++k) {
                        e.mapped_power[k] += .5 * weight * response(horizon_frame(slope, w, k + 1), w, eye, alpha);
                        e.mapped_furnace[k] += .5 * solid * response(horizon_frame(slope, eye, k + 1), eye, w, alpha);
                    }
                }
            }
        }
    }
    return e;
}

TEST(RendererMappedGeometry, FirstReflectionEnergy) {
    for (double r : widths) {
        for (auto v : {flat, slope, unit_xz(.8, .61), unit_xz(.8, .59), grazing}) {
            SCOPED_TRACE(std::format("r={} incident cosine={}", r, v.z));
            auto const coarse = integrate(v, r * r, 128);
            auto const e = integrate(v, r * r, 256);
            EXPECT_NEAR(e.planar, coarse.planar, .001);
            EXPECT_NEAR(e.local, coarse.local, .001);
            EXPECT_NEAR(e.intercepted, coarse.intercepted, .001);
            EXPECT_NEAR(e.escape, coarse.escape, .001);
            EXPECT_NEAR(e.furnace, coarse.furnace, .001);
            EXPECT_NEAR(e.local, e.escape + e.intercepted, 1e-9);
            EXPECT_NEAR(e.escape, e.furnace, 1e-9);
            EXPECT_GE(e.escape, 0.);
            EXPECT_GE(e.intercepted, 0.);
            EXPECT_LE(e.local, 1.001);
            std::cout << std::format("Groove r={} z={} local={} blocked={} escape={} furnace={}", r, v.z, e.local, e.intercepted, e.escape,
                                     e.furnace);
            for (unsigned k = 0; k < policies.size(); ++k) {
                EXPECT_NEAR(e.mapped_power[k], coarse.mapped_power[k], .001);
                EXPECT_NEAR(e.mapped_furnace[k], coarse.mapped_furnace[k], .001);
                std::cout << std::format(" {}={}/{}", renderer::hemisphere_names[static_cast<unsigned>(policies[k])], e.mapped_power[k],
                                         e.mapped_furnace[k]);
            }
            std::cout << '\n';
        }
    }
}

TEST(RendererMappedGeometryGpu, OutgoingPower) {
    // Uniform solid angle in the opening frame, independent of the
    // wall-aligned quadrature. The shader already projects the light.
    // Finer cosine spacing resolves the peak near the opening normal.
    constexpr unsigned elevations = 4096, azimuths = 384;
    auto const         samples = test::l3_probe("L3OpeningPower", widths.size() * elevations * azimuths);
    unsigned           offset = 0;
    for (double r : widths) {
        SCOPED_TRACE(r);
        auto const            ref = integrate(grazing, r * r, 256);
        std::array<double, 4> power{};
        for (unsigned j = 0; j < elevations; ++j) {
            double const cosine_out = (j + .5) / elevations;
            for (unsigned i = 0; i < azimuths; ++i) {
                auto const& value = samples.at(offset++);
                for (unsigned k = 0; k < 4; ++k) {
                    ASSERT_GE(value[k], 0.);
                    power[k] += value[k] * cosine_out;
                }
            }
        }
        for (auto& p : power) {
            p *= 2 * std::numbers::pi / (elevations * azimuths * grazing.z);
        }
        EXPECT_NEAR(power[0], ref.planar, .003);
        EXPECT_LE(power[0], 1.001);
        EXPECT_GT(std::abs(power[0] * grazing.z - ref.planar), .1);
        for (unsigned k = 0; k < policies.size(); ++k) {
            EXPECT_NEAR(power[k + 1], ref.mapped_power[k], .003);
        }
        std::cout << std::format("Outgoing r={} flat={} current={} tilt={} view_independent={}\n", r, power[0], power[1], power[2],
                                 power[3]);
    }
}

enum class Shape { Flat, Groove, Mapped };

scene::RenderWorldSnapshot surface(Shape shape, double r) {
    auto  world = test::world();
    auto& sun = world.lights.front();
    sun.entity = 3;
    sun.properties.shadows = true;
    sun.properties.color = {1, 1, 1};
    sun.properties.intensity = 1;
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.far_distance_m = 50;
    for (unsigned i = 0; i < 2; ++i) {
        float const sign = i == 0 ? 1.F : -1.F;
        float const depth = shape == Shape::Groove ? 3.F : 0.F;
        float const x = i == 0 ? -4.F : 0.F;
        auto&       wall = world.sections.emplace_back(test::section(i + 1));
        auto        mesh = std::make_shared<assets::MeshAsset>();
        // Engine world Z increases into the groove.
        for (auto u : {0.F, 1.F}) {
            float const z = i == 0 ? depth * u : depth * (1 - u);
            for (auto y : {-1.F, 1.F}) {
                mesh->vertices.push_back({.position = {x + 4 * u, y, z},
                                          .normal = {sign * depth / 5, 0, depth > 0 ? -.8F : -1.F},
                                          .uv = {u, .5F - .5F * y},
                                          .tangent = {depth > 0 ? .8F : 1.F, 0, sign * depth / 5, 1}});
            }
        }
        mesh->indices = {0, 1, 2, 2, 1, 3};
        mesh->min = {x, -1, 0};
        mesh->max = {x + 4, 1, depth};
        wall.mesh = mesh;
        wall.material.base_color = {1, 1, 1};
        wall.material.roughness = float(r);
        wall.material.metallic = 1;
        wall.material.double_sided = false;
        if (shape == Shape::Mapped) {
            // Exactly representable signed XYZ (+/-3/8,0,1/2) normalizes
            // to the same 3:4 slope without an 8-bit or BC perturbation.
            auto image = std::make_shared<assets::ImageAsset>();
            image->encoded = platform::encode_pfm({.width = 1, .height = 1, .pixels = {.5F + sign * .1875F, .5F, .75F, 1.F}});
            wall.material.normal_texture.image = image;
            wall.material.normal_texture.color_space = assets::TextureColorSpace::Linear;
        }
    }
    return world;
}

constexpr unsigned   width = 512, height = 8;
constexpr std::array shape_names{"flat", "groove", "mapped"};

void compare_opening(renderer::Renderer& viewer, scene::RenderWorldSnapshot const& world, renderer::FrameOptions frame,
                     test::PrimaryCase provider, Shape shape, Pair const& pair, double r, unsigned mode) {
    using namespace renderer;
    auto const& [name, v, l] = pair;
    auto const& camera = world.camera;
    auto const  policy = policies[mode - 1];
    auto const  label = hemisphere_names[static_cast<unsigned>(policy)];
    SCOPED_TRACE(std::format("{} shape={} {} {} r={}", provider.label, shape_names[static_cast<unsigned>(shape)], name, label, r));
    frame.normal_comparison.hemisphere = policy;
    viewer.draw(camera, frame);
    auto const& plan = viewer.frame_plan();
    ASSERT_TRUE(plan.available() && provider.matches(plan));
    ASSERT_EQ(plan.visibility.effective, FrameProvider::RayTracedShadows);
    ASSERT_EQ(plan.effective.normal_comparison.hemisphere, policy);
    auto const     ids = viewer.capture_surface_ids();
    auto const     guides = viewer.capture_linear(Output::Normals);
    auto const     direct = viewer.capture_linear(Output::DirectSpecular);
    unsigned const start = width * (height / 2);
    double         sum = 0, expected = 0, unshadowed = 0, peak = 0, replay = 0;
    unsigned       misses = 0, checked = 0;
    double         worst = 0, worst_relative = 0;
    for (unsigned wall = 0; wall < 2; ++wall) {
        double const sign = wall == 0 ? 1. : -1.;
        auto const   eye = across(v, sign), light = across(l, sign);
        auto const   n = shape == Shape::Mapped ? horizon_frame(slope, eye, mode) : shape == Shape::Flat ? flat : slope;
        double const share = shape == Shape::Groove ? projected(eye) * exposed(eye) : .5;
        double const lit = shape == Shape::Groove ? projected(eye) * std::min(exposed(eye), exposed(light)) : .5;
        double const value = response(n, eye, light, r * r);
        peak = std::max(peak, value);
        expected += lit * value;
        unshadowed += share * value;
        unsigned seen = 0, bright = 0;
        for (unsigned col = 0; col < width; ++col) {
            unsigned const p = start + (wall == 0 ? col : width - 1 - col);
            ASSERT_TRUE(ids.pixels.at(p) == 1 || ids.pixels.at(p) == 2) << col;
            if (ids.pixels[p] != wall + 1) {
                continue;
            }
            ++seen;
            double const pixel = direct.pixels.at(4 * p);
            ASSERT_TRUE(std::isfinite(pixel) && pixel >= 0);
            sum += pixel;
            bright += pixel > 1e-6;
            ASSERT_NEAR(guides.pixels.at(4 * p), sign * n.x, .001) << col;
            ASSERT_NEAR(guides.pixels.at(4 * p + 1), 0, .001) << col;
            ASSERT_NEAR(guides.pixels.at(4 * p + 2), -n.z, .001) << col;
            double const x = (col + .5) / width;
            ASSERT_LE(x, share + 2. / width);
            Direction const stored{sign * guides.pixels.at(4 * p), 0, -guides.pixels.at(4 * p + 2)};
            double const    replay_value =
                frame.software_primary() ? response(stored, eye, light, r * r, std::hypot(stored.x, stored.z)) : value;
            replay += x < lit ? replay_value : 0.;
            if (std::abs(x - lit) > 2. / width) {
                double const predicted = x < lit ? value : 0.;
                double const input = x < lit ? replay_value : 0.;
                ASSERT_NEAR(pixel, input, .005 * input + 1e-6) << col;
                // Keep the ideal end-to-end target visible independently
                // of the diagnostic replay of the packed lighting input.
                ++checked;
                double const error = std::abs(pixel - predicted);
                if (error > .005 * predicted + 1e-6) {
                    ++misses;
                    if (predicted > 0) {
                        worst_relative = std::max(worst_relative, error / predicted);
                    }
                }
                worst = std::max(worst, error);
            }
        }
        ASSERT_NEAR(double(seen) / width, share, 2. / width);
        ASSERT_NEAR(double(bright) / width, value > 1e-6 ? lit : 0., 2. / width);
    }
    sum /= width;
    replay /= width;
    ASSERT_NEAR(sum, replay, .005 * replay + 1e-6 + 4 * peak / width);
    if (shape == Shape::Groove) {
        EXPECT_NEAR(expected, opening(v, l, r * r), 1e-9);
        if (v.x == 0 && l.x == grazing.x && mode == 1) {
            frame.technique = Technique::Off;
            viewer.draw(camera, frame);
            auto const control = viewer.capture_linear(Output::DirectSpecular);
            double     average = 0;
            for (unsigned col = 0; col < width; ++col) {
                average += control.pixels.at(4 * (start + col)) / width;
            }
            EXPECT_NEAR(average, unshadowed, .005 * unshadowed + 1e-6);
            EXPECT_GT(average, 1.5 * sum);
        }
    }
    std::cout << std::format(
        "Opening {} shape={} {} {} r={} direct={} reference={} replay={} ideal_misses={} checked={} worst={} relative_miss={}\n",
        provider.label, shape_names[static_cast<unsigned>(shape)], name, label, r, sum, expected, replay, misses, checked, worst,
        worst_relative);
}

TEST(RendererMappedGeometryGpu, ProjectedFootprint) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.capture_guides = true;
    select_frame_output(frame, Output::DirectSpecular);

    for (auto shape : {Shape::Flat, Shape::Groove, Shape::Mapped}) {
        for (double r : widths) {
            auto world = surface(shape, r);
            for (auto const& pair : pairs) {
                auto const& [name, v, l] = pair;
                auto& camera = world.camera;
                camera.position = {float(12 * v.x), 0, float(-12 * v.z)};
                camera.yaw = float(-std::atan2(v.x, v.z));
                camera.orthographic_width_m = float(8 * v.z);
                camera.orthographic_height_m = camera.orthographic_width_m * height / width;
                world.lights.front().properties.direction = {float(l.x), 0, float(-l.z)};
                test::publish(viewer, world, true);

                for (auto const& provider : test::primary_cases) {
                    provider.apply(frame);
                    for (unsigned mode = 1; mode <= policies.size(); ++mode) {
                        ASSERT_NO_FATAL_FAILURE(compare_opening(viewer, world, frame, provider, shape, pair, r, mode));
                    }
                }
            }
        }
    }
}
} // namespace
