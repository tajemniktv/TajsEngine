#include "engine/assets/asset_database.h"
#include "engine/platform/image.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
using namespace renderer;

struct Point {
    double x, y;
};
struct Vertex {
    double x, y, z;
};
struct Face {
    scene::EntityId       surface;
    std::array<Vertex, 3> vertices;
};
using Polygon = std::vector<Point>;
using Weights = std::map<scene::EntityId, double>;
constexpr double near_depth = .5, far_depth = 8.;

double edge(Point a, Point b, Point p) { return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x); }

struct DepthPlane {
    double x, y, offset;
    double at(Point p) const { return x * p.x + y * p.y + offset; }
};

// Linear half-plane clipping retains the convex CCW polygon.
Polygon clip(Polygon const& polygon, auto distance) {
    Polygon result;
    if (polygon.empty()) {
        return result;
    }
    auto previous = polygon.back();
    auto previous_distance = distance(previous);
    for (auto point : polygon) {
        double const current_distance = distance(point);
        if ((current_distance >= 0) != (previous_distance >= 0)) {
            double const t = previous_distance / (previous_distance - current_distance);
            result.push_back({std::lerp(previous.x, point.x, t), std::lerp(previous.y, point.y, t)});
        }
        if (current_distance >= 0) {
            result.push_back(point);
        }
        previous = point;
        previous_distance = current_distance;
    }
    return result;
}

double area(Polygon const& polygon) {
    double twice_area = 0.;
    for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
        twice_area += edge(polygon.front(), polygon[i], polygon[i + 1]);
    }
    return twice_area * .5;
}

struct Region {
    scene::EntityId surface;
    DepthPlane      depth;
    Polygon         polygon;
};

Region pixel_region(Face const& face) {
    auto const [a, b, c] = face.vertices;
    Polygon      polygon{{a.x, a.y}, {b.x, b.y}, {c.x, c.y}};
    double const determinant = edge(polygon[0], polygon[1], polygon[2]);
    if (determinant == 0 || !std::isfinite(determinant)) {
        return {face.surface, {}, {}};
    }
    double const     x = ((b.z - a.z) * (c.y - a.y) - (c.z - a.z) * (b.y - a.y)) / determinant;
    double const     y = ((b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z)) / determinant;
    DepthPlane const depth{x, y, a.z - x * a.x - y * a.y};
    // The far plane is exclusive. A coplanar face is the only case
    // where its boundary changes the integrated weight.
    if (depth.x == 0 && depth.y == 0 && depth.offset == far_depth) {
        return {face.surface, depth, {}};
    }
    if (determinant < 0) {
        std::swap(polygon[1], polygon[2]);
    }
    polygon = clip(polygon, [&](Point p) { return depth.at(p) - near_depth; });
    polygon = clip(polygon, [&](Point p) { return far_depth - depth.at(p); });
    polygon = clip(polygon, [](Point p) { return p.x; });
    polygon = clip(polygon, [](Point p) { return 1. - p.x; });
    polygon = clip(polygon, [](Point p) { return p.y; });
    polygon = clip(polygon, [](Point p) { return 1. - p.y; });
    return {face.surface, depth, std::move(polygon)};
}

// Partition each remaining fragment along the occluder's edges. Once
// outside an edge, a piece cannot be inside the convex occluder.
std::vector<Polygon> subtract(std::vector<Polygon> const& fragments, Polygon const& occluder) {
    std::vector<Polygon> result;
    for (auto inside : fragments) {
        for (std::size_t i = 0; i < occluder.size() && !inside.empty(); ++i) {
            auto const a = occluder[i], b = occluder[(i + 1) % occluder.size()];
            if (a.x == b.x && a.y == b.y) {
                continue;
            }
            auto outside = clip(inside, [&](Point p) { return -edge(a, b, p); });
            if (area(outside) > 0) {
                result.push_back(std::move(outside));
            }
            inside = clip(inside, [&](Point p) { return edge(a, b, p); });
        }
    }
    return result;
}

// Unit box filter on opaque orthographic faces. On a positive-area
// depth tie, the lower surface ID wins. Adjacent triangles of one
// surface share their edges, which contribute zero area.
Weights integrate(std::span<Face const> faces) {
    std::vector<Region> regions;
    for (auto const& face : faces) {
        auto region = pixel_region(face);
        if (area(region.polygon) > 0) {
            regions.push_back(std::move(region));
        }
    }
    Weights weights{{0, 1.}};
    for (auto const& region : regions) {
        std::vector<Polygon> fragments{region.polygon};
        for (auto const& other : regions) {
            DepthPlane const difference{region.depth.x - other.depth.x, region.depth.y - other.depth.y,
                                        region.depth.offset - other.depth.offset};
            if (difference.x == 0 && difference.y == 0 && difference.offset <= 0 &&
                (difference.offset < 0 || other.surface >= region.surface)) {
                continue;
            }
            auto const occluder = clip(other.polygon, [&](Point p) { return difference.at(p); });
            if (area(occluder) > 0) {
                fragments = subtract(fragments, occluder);
            }
        }
        for (auto const& fragment : fragments) {
            double const weight = area(fragment);
            if (weight > 0) {
                weights[region.surface] += weight;
                weights[0] -= weight;
            }
        }
    }
    return weights;
}

// Sample point visibility directly from projected barycentrics. This
// path uses neither the polygon cutter nor the affine depth planes.
scene::EntityId sample(std::span<Face const> faces, Point p) {
    scene::EntityId winner = 0;
    double          distance = far_depth;
    for (auto const& face : faces) {
        auto const [a, b, c] = face.vertices;
        Point const  ab{b.x - a.x, b.y - a.y}, ac{c.x - a.x, c.y - a.y}, ap{p.x - a.x, p.y - a.y};
        double const divisor = ab.x * ac.y - ab.y * ac.x;
        if (divisor == 0 || !std::isfinite(divisor)) {
            continue;
        }
        double const u = (ap.x * ac.y - ap.y * ac.x) / divisor;
        double const v = (ab.x * ap.y - ab.y * ap.x) / divisor;
        double const z = a.z + u * (b.z - a.z) + v * (c.z - a.z);
        if (std::isfinite(z) && u >= 0 && v >= 0 && u + v <= 1 && z >= near_depth &&
            (z < distance || (z == distance && face.surface < winner))) {
            winner = face.surface;
            distance = z;
        }
    }
    return winner;
}

Weights sample_grid(std::span<Face const> faces, unsigned size, Point phase) {
    std::map<scene::EntityId, unsigned> counts;
    for (unsigned y = 0; y < size; ++y) {
        for (unsigned x = 0; x < size; ++x) {
            ++counts[sample(faces, {(x + phase.x) / size, (y + phase.y) / size})];
        }
    }
    Weights weights;
    for (auto const& [surface, count] : counts) {
        weights.emplace(surface, count / double(size * size));
    }
    return weights;
}

bool matches(Weights const& observed, Weights const& expected, double tolerance) {
    if (observed.size() != expected.size()) {
        return false;
    }
    double total = 0.;
    for (auto const& [surface, weight] : observed) {
        auto const found = expected.find(surface);
        if (!std::isfinite(weight) || weight < -tolerance || found == expected.end() || std::abs(weight - found->second) > tolerance) {
            return false;
        }
        total += weight;
    }
    return std::abs(total - 1.) <= tolerance;
}

constexpr std::array panels{
    Face{1, {{{0, 0, .25}, {1, 0, .75}, {0, .75, .75}}}}, Face{2, {{{0, 0, 2}, {.25, 0, 2}, {.25, 1, 2}}}},
    Face{2, {{{0, 0, 2}, {.25, 1, 2}, {0, 1, 2}}}},       Face{3, {{{.25, 0, 2}, {.75, 0, 2}, {.75, 1, 2}}}},
    Face{3, {{{.25, 0, 2}, {.75, 1, 2}, {.25, 1, 2}}}},
};
Weights const    panel_weights{{0, 29. / 128}, {1, 36. / 128}, {2, 20. / 128}, {3, 43. / 128}};
constexpr double tolerance = 1e-12;

TEST(RendererPixelReferenceCpu, ClippedOpaqueBoxPixel) {
    auto const weights = integrate(panels);
    EXPECT_TRUE(matches(weights, panel_weights, tolerance));
    EXPECT_EQ(sample(panels, {.5, .5}), 3U);

    auto reordered = panels;
    std::reverse(reordered.begin(), reordered.end());
    EXPECT_TRUE(matches(integrate(reordered), panel_weights, tolerance));
    std::vector<Face> duplicated(panels.begin(), panels.end());
    duplicated.push_back(panels.front());
    EXPECT_FALSE(matches(integrate(duplicated), panel_weights, tolerance));

    // Width 1/1024, fully in front of the backing and away from the
    // midpoint. Included area is 1/2048, despite no center hit.
    constexpr std::array sliver{Face{4, {{{.25, 0, 1}, {.25 + 1. / 1024, 0, 1}, {.25, 1, 1}}}}};
    EXPECT_TRUE(matches(integrate(sliver), {{0, 1. - 1. / 2048}, {4, 1. / 2048}}, tolerance));
    EXPECT_EQ(sample(sliver, {.5, .5}), 0U);
    constexpr std::array degenerate{Face{4, {{{0, 0, 1}, {.25, .25, 1}, {.5, .5, 1}}}}};
    EXPECT_TRUE(matches(integrate(degenerate), {{0, 1.}}, tolerance));
    EXPECT_TRUE(matches(integrate({}), {{0, 1.}}, tolerance));
    constexpr std::array full{Face{4, {{{-1, -1, 1}, {3, -1, 1}, {-1, 3, 1}}}}};
    EXPECT_TRUE(matches(integrate(full), {{0, 0.}, {4, 1.}}, tolerance));
    constexpr std::array at_far{Face{4, {{{-1, -1, far_depth}, {3, -1, far_depth}, {-1, 3, far_depth}}}}};
    EXPECT_TRUE(matches(integrate(at_far), {{0, 1.}}, tolerance));
    EXPECT_EQ(sample(at_far, {.5, .5}), 0U);
    auto tied = std::array{full.front(), full.front()};
    tied.front().surface = 5;
    EXPECT_TRUE(matches(integrate(tied), {{0, 0.}, {4, 1.}}, tolerance));
    EXPECT_EQ(sample(tied, {.5, .5}), 4U);
}

TEST(RendererPixelReferenceCpu, CrossingDepthPartition) {
    std::array faces{
        Face{1, {{{0, 0, 1}, {1, 0, 1}, {0, 1, 1}}}},
        Face{2, {{{0, 0, 2. / 3}, {1, 0, 5. / 3}, {0, 1, 2. / 3}}}},
    };
    // Face 2 wins x < 1/3 inside x+y <= 1. Its area is
    // integral_0^(1/3) (1-x) dx = 5/18. The remaining triangle is 2/9.
    Weights const expected{{0, .5}, {1, 2. / 9}, {2, 5. / 18}};
    EXPECT_TRUE(matches(integrate(faces), expected, tolerance));
    EXPECT_FALSE(matches(integrate(faces), {{0, .5}, {1, 5. / 18}, {2, 2. / 9}}, tolerance));
    std::reverse(faces.begin(), faces.end());
    EXPECT_TRUE(matches(integrate(faces), expected, tolerance));
    // Use asymmetric sample phases to avoid sampling the diagonal at ties.
    // Residual uncertainty is bounded by the cells along the two straight
    // boundaries, so those cells contribute at most 3/N to a weight.
    for (Point const phase : {Point{.125, .375}, Point{.625, .875}}) {
        auto const coarse = sample_grid(faces, 256, phase);
        auto const fine = sample_grid(faces, 1024, phase);
        EXPECT_TRUE(matches(coarse, expected, 3. / 256));
        EXPECT_TRUE(matches(fine, expected, 3. / 1024));
        EXPECT_TRUE(matches(fine, coarse, 3. / 256 + 3. / 1024));
    }
}

using Color = std::array<float, 3>;
constexpr std::array colors{Color{}, Color{.75F, .125F, .25F}, Color{.125F, .75F, .25F}, Color{.25F, .125F, .75F}};

scene::RenderWorldSnapshot panel_world(std::span<Face const> faces, std::span<Color const> base_colors) {
    auto world = test::world();
    world.lights.clear();
    world.environment.strength = 0;
    world.camera.position = {};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.near_distance_m = float(near_depth);
    world.camera.far_distance_m = float(far_depth);
    for (scene::EntityId surface = 1; surface < base_colors.size(); ++surface) {
        auto mesh = std::make_shared<assets::MeshAsset>();
        mesh->min = {-.5F, -.5F, .25F};
        mesh->max = {.5F, .5F, 2.F};
        for (auto const& face : faces) {
            if (face.surface != surface) {
                continue;
            }
            for (auto const point : face.vertices) {
                mesh->indices.push_back(static_cast<unsigned>(mesh->vertices.size()));
                auto const u = float(point.x), v = float(point.y);
                mesh->vertices.push_back({.position = {float(point.x - .5), float(.5 - point.y), float(point.z)},
                                          .normal = {0, 0, -1},
                                          .uv = surface == 3 ? DirectX::XMFLOAT2{v, u} : DirectX::XMFLOAT2{u, v}});
            }
        }
        auto& section = world.sections.emplace_back(test::section(surface));
        section.mesh = std::move(mesh);
        section.material.double_sided = true;
        section.material.unlit = true;
        auto const color = base_colors[surface];
        section.material.base_color = {color[0], color[1], color[2]};
    }
    return world;
}

TEST(RendererPixelReferenceGpu, ClippedPanelsCenterAndBoxSamples) {
    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned size = 32, pixel = 16 * size + 16;
    constexpr double   gpu_color_tolerance = 1e-6;
    view.resize(size, size);

    auto world = panel_world(panels, colors);
    for (auto const provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        auto frame = geometry_fixture_options(Output::SurfaceId);
        provider.apply(frame);
        test::publish(view, world, frame.software_primary());

        // The large view puts the unit pixel at (16,16). That center sees
        // only the right backing chart despite the foreground's area.
        auto camera = world.camera;
        camera.position = {-.5F, .5F, 0};
        camera.orthographic_width_m = camera.orthographic_height_m = size;
        view.draw(camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        ASSERT_TRUE(provider.matches(view.frame_plan()));
        EXPECT_EQ(view.capture_linear(Output::SurfaceId).pixels.at(4 * pixel), 3.F);

        // A separate orthographic view places a 32x32 sample grid inside
        // that pixel. No center hits a foreground or chart boundary.
        camera.position = {};
        camera.orthographic_width_m = camera.orthographic_height_m = 1;
        view.draw(camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        ASSERT_TRUE(provider.matches(view.frame_plan()));
        auto const ids = view.capture_linear(Output::SurfaceId);
        frame.output = Output::BaseColor;
        view.draw(camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        ASSERT_TRUE(provider.matches(view.frame_plan()));
        auto const colors_linear = view.capture_linear(Output::BaseColor);
        frame.output = Output::Uv0;
        view.draw(camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        ASSERT_TRUE(provider.matches(view.frame_plan()));
        auto const uv = view.capture_linear(Output::Uv0);

        Weights               weights;
        std::array<double, 3> integrated{};
        for (unsigned y = 0; y < size; ++y) {
            for (unsigned x = 0; x < size; ++x) {
                SCOPED_TRACE(y * size + x);
                Point const sample_point{(x + .5) / size, (y + .5) / size};
                auto const  expected = sample(panels, sample_point);
                auto const  offset = 4 * (y * size + x);
                auto const  id = ids.pixels.at(offset);
                ASSERT_EQ(id, float(expected));
                weights[static_cast<scene::EntityId>(id)] += 1. / (size * size);
                if (expected != 0) {
                    // The right backing swaps the axes. Raw UVs can
                    // distinguish it from the neighboring left chart.
                    ASSERT_NEAR(uv.pixels.at(offset), expected == 3 ? sample_point.y : sample_point.x, 3e-4);
                    ASSERT_NEAR(uv.pixels.at(offset + 1), expected == 3 ? sample_point.x : sample_point.y, 3e-4);
                }
                for (unsigned c = 0; c < integrated.size(); ++c) {
                    float const channel = colors_linear.pixels.at(offset + c);
                    ASSERT_NEAR(channel, colors.at(expected)[c], gpu_color_tolerance);
                    integrated[c] += channel / double(size * size);
                }
            }
        }
        // This fixture's exact weights are also exactly represented by
        // the 32x32 sample counts. The CPU test shows a sliver that is not.
        EXPECT_TRUE(matches(weights, panel_weights, tolerance));
        for (unsigned c = 0; c < integrated.size(); ++c) {
            double expected = 0;
            for (auto const& [surface, weight] : panel_weights) {
                expected += weight * colors.at(surface)[c];
            }
            // A normalized average cannot amplify the per-sample absolute
            // error from FP32 interpolation of the vertex color.
            EXPECT_NEAR(integrated[c], expected, gpu_color_tolerance);
        }
    }
}

TEST(RendererPixelReferenceGpu, RoughnessExpressionsOnOverlappingPanels) {
    using namespace assets;
    using enum RoughnessChannel;

    constexpr std::array faces{
        Face{1, {{{0, 0, 1}, {.375, 0, 1}, {.375, 1, 1}}}},
        Face{1, {{{0, 0, 1}, {.375, 1, 1}, {0, 1, 1}}}},
        Face{2, {{{0, 0, 2}, {1, 0, 2}, {1, 1, 2}}}},
        Face{2, {{{0, 0, 2}, {1, 1, 2}, {0, 1, 2}}}},
    };
    Weights const expected_weights{{0, 0.}, {1, .375}, {2, .625}};
    ASSERT_TRUE(matches(integrate(faces), expected_weights, tolerance));

    AssetDatabase assets;
    auto const    texel = [](std::array<std::uint8_t, 4> channels) {
        auto image = std::make_shared<ImageAsset const>(
            ImageAsset{platform::encode_texture_png({1, 1, std::vector<std::uint8_t>(channels.begin(), channels.end())})});
        return Texture2DAsset{.image = std::move(image), .color_space = TextureColorSpace::Linear, .generate_mips = false};
    };
    auto const           packed = assets.create("Packed", texel({203, 128, 0, 9}));
    auto const           roughness = assets.create("Split roughness", texel({128, 17, 211, 255}));
    auto const           metallic = assets.create("Split metallic", texel({0, 219, 217, 255}));
    auto const           gloss = assets.create("Roughness-only gloss", texel({103, 55, 0, 127}));
    constexpr Color      base{.125F, .5F, .875F};
    constexpr std::array base_colors{Color{}, base, base};
    MaterialAsset        material{};
    material.surface.base_color = {base[0], base[1], base[2]};
    material.surface.roughness = 1.F;
    material.surface.index_of_refraction = 1.5F;
    material.surface.specular_factor = 1.F;
    material.surface.double_sided = true;
    auto const                front = assets.create("Front", material);
    auto const                back = assets.create("Back", material);
    auto const                instance = assets.create("Front variant", MaterialInstanceAsset{.parent = front});
    constexpr auto            slot = "metallic_roughness_texture";
    constexpr TextureSampling nearest{TextureFilter::Nearest, TextureFilter::Nearest, TextureMipFilter::Nearest};
    assets.set_material_texture(back, slot, AssetTextureBinding{.texture = packed, .sampling = nearest});
    assets.set_material_texture(
        front, slot,
        AssetTextureBinding{.texture = roughness,
                            .sampling = nearest,
                            .metallic_roughness = MetallicRoughnessExpression{.channels = {Red, Red}, .metallic_texture = metallic}});
    AssetTextureBinding const gloss_binding{.texture = gloss,
                                            .sampling = nearest,
                                            .metallic_roughness =
                                                MetallicRoughnessExpression{.channels = {Alpha, Blue, true}, .metallic_texture = {}}};

    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned size = 16;
    view.resize(size, size);
    auto world = panel_world(faces, base_colors);
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 1;
    world.lights = test::world().lights;
    auto& light = world.lights.front().properties;
    light.direction = {0, 0, -1};
    light.color = {1, 1, 1};
    light.intensity = 1.F;
    light.shadows = false;
    auto const back_product = assets.resolve_material(back).metallic_roughness_texture.image;
    for (unsigned step = 0; step < 4; ++step) {
        SCOPED_TRACE(step);
        if (step == 1) {
            assets.set_material_texture(instance, slot, gloss_binding);
        }
        if (step == 2) {
            assets.replace(gloss, texel({103, 55, 0, 63}));
        }
        if (step == 3) {
            assets.set_material_texture(instance, slot, std::nullopt);
        }
        world.sections[0].material = assets.resolve_material(instance);
        world.sections[1].material = assets.resolve_material(back);
        EXPECT_EQ(world.sections[1].material.metallic_roughness_texture.image, back_product);
        auto const upload = test::publish(view, world, true);
        if (step > 0) {
            EXPECT_EQ(upload.mesh_uploads, 0U);
            EXPECT_FALSE(upload.ray_blas_uploaded);
        }
        for (auto const provider : test::primary_cases) {
            SCOPED_TRACE(provider.label);
            FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
            frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
            frame.transmission = frame.participating_media = false;
            frame.specular_indirect = scene::SpecularIndirect::Off;
            frame.diffuse_indirect = scene::DiffuseIndirect::Off;
            provider.apply(frame);
            select_frame_output(frame, Output::SurfaceId);
            view.draw(world.camera, frame);
            ASSERT_TRUE(view.frame_plan().available());
            ASSERT_TRUE(provider.matches(view.frame_plan()));
            auto const ids = view.capture_linear(Output::SurfaceId);
            Weights    weights{{0, 0.}};
            for (unsigned i = 0; i < size * size; ++i) {
                auto const id = ids.pixels.at(4 * i);
                ASSERT_EQ(id, i % size < 6 ? 1.F : 2.F);
                weights[static_cast<scene::EntityId>(id)] += 1. / (size * size);
            }
            EXPECT_TRUE(matches(weights, expected_weights, tolerance));

            for (auto output : {Output::Roughness, Output::DirectDiffuse, Output::DirectSpecular}) {
                SCOPED_TRACE(static_cast<int>(output));
                select_frame_output(frame, output);
                view.draw(world.camera, frame);
                ASSERT_TRUE(view.frame_plan().available());
                ASSERT_TRUE(provider.matches(view.frame_plan()));
                auto const image = view.capture_linear(output);
                for (unsigned i = 0; i < size * size; ++i) {
                    // Ortho view and directional light both face -Z.
                    // For a dielectric at normal incidence, Lambert uses
                    // two transmission factors and GGX has D=1/(pi r^4).
                    double const r = (step == 2 && i % size < 6 ? 192. : 128.) / 255.;
                    for (unsigned c = 0; c < base.size(); ++c) {
                        double const expected = output == Output::Roughness       ? r
                                                : output == Output::DirectDiffuse ? base[c] * .96 * .96 / std::numbers::pi
                                                                                  : .04 / (4. * std::numbers::pi * std::pow(r, 4));
                        ASSERT_NEAR(image.pixels.at(4 * i + c), expected, .002 * expected + 1e-6) << "pixel " << i;
                    }
                }
            }
        }
    }
}
} // namespace
