#include "tests/native/renderer/material_trial_fixture.h"
#include "tests/support/environment.h"
#include "tests/support/graphics.h"
#include "tests/support/posed_chart.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "editor/document_views.h"
#include "editor/scene_tools.h"
#include "editor/transform_gizmo.h"

#include "engine/assets/asset_database.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/platform/image.h"

#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <span>
#include <stdexcept>

namespace {
using namespace tajs;

using tajs::test::require;

std::shared_ptr<assets::MeshAsset> triangle(float const z, DirectX::XMFLOAT2 const uv = {0.25F, 0.5F}) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {
        {.position = {-2, -2, z}, .uv = uv, .uv1 = {0.75F, 0.5F}},
        {.position = {0, 2, z}, .uv = uv, .uv1 = {0.75F, 0.5F}},
        {.position = {2, -2, z}, .uv = uv, .uv1 = {0.75F, 0.5F}},
    };
    mesh->indices = {0, 1, 2};
    mesh->min = {-2, -2, z};
    mesh->max = {2, 2, z};
    return mesh;
}

scene::EvaluatedStaticMeshSection section(scene::EntityId const id, float const z) {
    scene::EvaluatedStaticMeshSection result;
    result.id = id;
    result.mesh = triangle(z);
    DirectX::XMStoreFloat4x4(&result.transform, DirectX::XMMatrixIdentity());
    return result;
}

scene::EntityId pick(scene::RenderWorldSnapshot const& world, std::optional<unsigned>* primitive = nullptr) {
    scene::Camera camera;
    camera.position = {0, 0, -6};
    return editor::pick_object(world, camera, 32, 24, 65, 49, primitive);
}

std::shared_ptr<assets::ImageAsset> two_texel_mask() {
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded = platform::encode_texture_png({.width = 2, .height = 1, .pixels = {255, 255, 255, 0, 255, 255, 255, 255}});
    return image;
}

void check_mask_picking(graphics::Device& device, scene::RenderWorldSnapshot const& world, unsigned left, unsigned right) {
    for (auto primary : {scene::PrimaryVisibility::Raster, scene::PrimaryVisibility::SoftwareRay}) {
        SCOPED_TRACE(static_cast<int>(primary));
        renderer::Renderer view(device, test::shader_assets());
        view.resize(64, 64);
        renderer::FrameOptions frame{.ambient_occlusion = false};
        frame.primary_visibility = primary;
        view.set_interactive_world(world, frame);
        view.draw(world.camera, frame);
        ASSERT_EQ(view.frame_plan().effective.software_primary(), primary == scene::PrimaryVisibility::SoftwareRay);
        auto const ids = view.capture_surface_ids();
        for (unsigned x : {31U, 32U}) {
            SCOPED_TRACE(x);
            auto const expected = x == 31 ? left : right;
            EXPECT_EQ(ids.pixels.at(20 * 64 + x), expected);
            EXPECT_EQ(editor::pick_object(world, world.camera, static_cast<float>(x), 20, 64, 64), expected);
        }
    }
}

void coverage() {
    scene::RenderWorldSnapshot world;
    world.sections = {section(10, 0), section(20, -1)};
    auto& front = world.sections.back();
    front.primitive = 2;
    front.material.alpha_blend = true;
    front.material.opacity = 0;
    require(pick(world) == 10, "A fully transparent placement must not intercept viewport selection.");
    front.material.opacity = 0.1F;
    std::optional<unsigned> primitive;
    require(pick(world, &primitive) == 20 && primitive == 2, "A material drop must identify the visible surface's primitive.");
    front.material.opacity = 0;
    front.material.alpha_blend = false;
    require(pick(world) == 20, "Opacity is inactive for opaque materials without an alpha cutoff.");
    front.material.alpha_cutoff = 0.5F;
    require(pick(world, &primitive) == 10 && primitive == 0, "A material drop through an alpha mask must target the surface behind it.");

    front.material.opacity = 1;
    front.material.base_color_texture.image = two_texel_mask();
    require(pick(world) == 10, "A base-color texture hole must expose the object behind it.");
    front.material.base_color_texture.texcoord = 1;
    require(pick(world) == 20, "Coverage must use the authored UV set.");
    front.material.base_color_texture.texcoord = 0;
    front.mesh = triangle(-1, {1.25F, 0.5F});
    require(pick(world) == 10, "Repeat addressing must wrap the mask at level zero.");
    front.material.base_color_texture.address_u = assets::TextureAddress::Clamp;
    require(pick(world) == 20, "Clamp addressing must retain the edge texel.");
    front.material.base_color_texture.address_u = assets::TextureAddress::Mirror;
    require(pick(world) == 20, "Mirror addressing must reflect odd UV intervals.");
    front.mesh = triangle(-1, {-0.25F, 0.5F});
    require(pick(world) == 10, "Negative mirrored UVs must sample the reflected first texel.");

    front.mesh = triangle(-1, {0.5F, 0.5F});
    front.material.alpha_cutoff = 0.49F;
    require(pick(world) == 20, "Bilinear coverage above the cutoff must remain selectable.");
    front.material.alpha_cutoff = 0.51F;
    require(pick(world) == 10, "Bilinear coverage below the cutoff must expose the next object.");

    // The nearest triangle can be a hole while a farther triangle in the same
    // section is solid. Rejecting the entire mesh after one hit is incorrect.
    auto       mesh = triangle(-2);
    auto const farther = triangle(-1, {0.75F, 0.5F});
    mesh->vertices.insert(mesh->vertices.end(), farther->vertices.begin(), farther->vertices.end());
    mesh->indices.insert(mesh->indices.end(), {3, 4, 5});
    mesh->max.z = -1;
    front.mesh = mesh;
    front.material.alpha_cutoff = 0.5F;
    require(pick(world) == 20, "Picking must continue through cutout triangles inside one mesh.");
    DirectX::XMStoreFloat4x4(&front.transform, DirectX::XMMatrixScaling(-1.5F, 0.7F, 2.0F));
    require(pick(world) == 20, "Mirrored nonuniform placements must preserve covered-hit selection.");
}

void point_and_line_coverage() {
    scene::RenderWorldSnapshot world;
    auto                       background = section(10, 2);
    auto                       points = std::make_shared<assets::MeshAsset>();
    points->topology = assets::MeshTopology::Points;
    points->vertices = {{.position = {0, 0, 0}}};
    points->indices = {0};
    auto front = section(20, 0);
    front.mesh = points;
    world.sections = {background, front};
    require(pick(world) == 20, "An authored point covers one viewport pixel and must remain selectable without triangle conversion.");
    front.material.alpha_blend = true;
    front.material.opacity = 0;
    world.sections.back() = front;
    require(pick(world) == 10, "A transparent point must not intercept surface selection.");
    auto lines = std::make_shared<assets::MeshAsset>();
    lines->topology = assets::MeshTopology::Lines;
    lines->vertices = {{.position = {-1, 0, 0}}, {.position = {1, 0, 0}}};
    lines->indices = {0, 1};
    front.mesh = lines;
    front.material.opacity = 1;
    world.sections.back() = front;
    require(pick(world) == 20, "Indexed line segments must participate in depth-ordered viewport selection.");
    world.sections.back().readers.camera = false;
    require(pick(world) == 10, "A caster excluded from camera visibility must not intercept a surface drop.");
    front.transform._43 = 3;
    world.sections.back() = front;
    require(pick(world) == 10, "A point/line behind an opaque triangle must not override its depth.");
    scene::Camera camera;
    camera.position = {0, 0, -6};
    front.transform._43 = 0;
    world.sections.back() = front;
    require(editor::pick_object(world, camera, 32, 25, 65, 49) == 10,
            "A one-pixel line must not acquire world-space thickness during picking.");
}

void terrain_and_foliage_picking() {
    scene::RenderWorldSnapshot world;
    auto                       terrain = section(10, -1);
    auto                       foliage = section(20, -2);
    terrain.primitive = 4;
    foliage.foliage_owner = terrain.id;
    world.sections = {terrain, foliage};

    scene::Camera camera;
    camera.position = {0, 0, -6};
    DirectX::XMFLOAT3       point{};
    std::optional<unsigned> primitive;
    auto const              pick_terrain = [&](scene::EvaluatedStaticMeshSection const* edit_surface, bool select_foliage) {
        return editor::pick_object(world, camera, 32, 24, 65, 49, &primitive, &point, edit_surface, select_foliage);
    };
    require(pick_terrain(nullptr, true) == terrain.id && !primitive && std::abs(point.z + 2.F) < .001F,
            "Clicking foliage selects its owner and returns the foliage hit without a terrain material slot.");
    require(pick_terrain(nullptr, false) == terrain.id && primitive == terrain.primitive && std::abs(point.z + 1.F) < .001F,
            "A terrain edit ignores foliage and returns the authored terrain hit.");
    auto const frozen = section(terrain.id, 1);
    require(pick_terrain(&frozen, false) == terrain.id && !primitive && std::abs(point.z - 1.F) < .001F,
            "The frozen edit mesh replaces the currently displayed terrain for picking.");
}

void reflected_gizmo() {
    using namespace DirectX;
    XMFLOAT2 const viewport{641, 479};
    auto const     world = XMMatrixTranslation(.25F, .4F, 0);
    auto const     mirrored_pixel = [&](XMFLOAT2 first, XMFLOAT2 reflected) {
        return std::abs(first.x - reflected.x) < .001F && std::abs(first.y + reflected.y - (viewport.y - 1.F)) < .001F;
    };
    for (auto kind : {scene::CameraProjection::Perspective, scene::CameraProjection::Orthographic}) {
        for (float roll : {0.F, .37F}) {
            scene::Camera camera{
                .position = {0, 0, -6}, .projection_kind = kind, .orthographic_width_m = 8, .orthographic_height_m = 6, .roll = roll};
            auto reflected_camera = camera;
            reflected_camera.reflected_y = true;
            auto const first = editor::make_transform_gizmo(camera, world, viewport, editor::TransformTool::Combined, false);
            auto const reflected = editor::make_transform_gizmo(reflected_camera, world, viewport, editor::TransformTool::Combined, false);
            require(first && reflected && first->span_m > 0 && reflected->span_m > 0 && first->span_m == reflected->span_m,
                    "A reflected camera must retain a positive unchanged physical gizmo size.");
            require(mirrored_pixel(first->center, reflected->center), "The gizmo center must follow the reflected film projection.");
            for (unsigned axis = 0; axis < first->axes.size(); ++axis) {
                auto const& original_handle = first->axes[axis];
                auto const& reflected_handle = reflected->axes[axis];
                require(original_handle.tip.has_value() == reflected_handle.tip.has_value(),
                        "Film reflection must retain the same visible positive-axis handles.");
                if (original_handle.tip) {
                    require(mirrored_pixel(*original_handle.tip, *reflected_handle.tip),
                            "Film reflection must mirror handle pixels without reversing their physical axes.");
                }
                for (std::size_t point = 0; point < original_handle.ring.size(); ++point) {
                    auto const& original_point = original_handle.ring[point];
                    auto const& reflected_point = reflected_handle.ring[point];
                    require(original_point.has_value() == reflected_point.has_value() &&
                                (!original_point || mirrored_pixel(*original_point, *reflected_point)),
                            "Each rotation-ring point must preserve its physical angle under film reflection.");
                }
            }
            for (unsigned axis : {0U, 1U}) {
                require(first->axes[axis].tip && reflected->axes[axis].tip, "Both in-plane gizmo handles must be visible.");
                auto const start = *first->axes[axis].tip;
                auto const reflected_start = *reflected->axes[axis].tip;
                auto const drag = editor::begin_axis_drag(*first, camera, start, viewport);
                auto const reflected_drag = editor::begin_axis_drag(*reflected, reflected_camera, reflected_start, viewport);
                require(drag && reflected_drag && drag->axis == axis && reflected_drag->axis == axis,
                        "Reflected handle picking must retain the same world axis.");
                XMFLOAT2 const finish{start.x + .3F * (start.x - first->center.x), start.y + .3F * (start.y - first->center.y)};
                XMFLOAT2 const reflected_finish{finish.x, viewport.y - 1.F - finish.y};
                auto const     distance = editor::axis_drag_distance(*drag, first->origin, camera, finish, viewport);
                auto const     reflected_distance =
                    editor::axis_drag_distance(*reflected_drag, reflected->origin, reflected_camera, reflected_finish, viewport);
                require(distance && reflected_distance && *distance > 0 && *reflected_distance > 0 &&
                            std::abs(*distance - *reflected_distance) < .001F,
                        "Dragging outward on a reflected handle must preserve positive world-axis displacement.");
            }
        }
    }
}
} // namespace

TEST(EditorViewportPicking, Placement) {
    scene::Camera camera;
    camera.position = {0, 0, -6};
    scene::RenderWorldSnapshot world;
    world.sections = {section(10, 0), section(20, -1)};
    bool       surface = false;
    auto const hit = editor::placement_target(world, camera, {32, 24}, {65, 49}, 3.F, surface);
    require(surface && std::abs(hit.z + 1.F) < .001F, "Placement must use the front visible surface.");
    scene::Bounds const bounds{{10, 4, 20}, {14, 8, 24}};
    auto const          moved = editor::placement_translation(bounds, {1, 7, 3}, true);
    require(moved.x == -11 && moved.y == 3 && moved.z == -19, "The base center of off-origin geometry must rest on the elevated hit.");
    world.sections.clear();
    auto const miss = editor::placement_target(world, camera, {32, 24}, {65, 49}, 3.F, surface);
    auto const fallback = editor::placement_translation(bounds, miss, surface);
    require(!surface && std::abs(fallback.z + 25.F) < .001F && std::abs(fallback.y + 6.F) < .001F,
            "Empty space must center the model on the fallback plane.");
}

TEST(EditorViewportPicking, CollisionOverlayClipsAndBoundsLargeMeshes) {
    scene::Camera                          camera{.position = {0, 0, -6}};
    std::vector<renderer::OverlayTriangle> overlay;
    assets::SharedCollisionGeometry        geometry{};
    geometry.triangles.push_back({.mesh = triangle(-10.F)});
    editor::draw_collision(geometry, camera, {640, 480}, overlay);
    EXPECT_TRUE(overlay.empty());
    auto mesh = triangle(0.F);
    geometry.triangles.push_back({.mesh = mesh});
    editor::draw_collision(geometry, camera, {640, 480}, overlay);
    EXPECT_EQ(overlay.size(), 6U);
    overlay.clear();
    geometry.triangles.erase(geometry.triangles.begin());
    for (unsigned i = 0; i < 4000; ++i) {
        mesh->indices.insert(mesh->indices.end(), {0, 1, 2});
    }
    editor::draw_collision(geometry, camera, {640, 480}, overlay);
    EXPECT_EQ(overlay.size(), 6 * editor::collision_preview_triangle_limit);
}

TEST(EditorViewportPicking, Coverage) { coverage(); }

TEST(EditorViewportPicking, EarlierPickSurvivesRepackingButNotDeletion) {
    scene::SceneDocument       document;
    auto const                 target = document.insert({.name = "target", .id = 1});
    auto const                 other = document.insert({.name = "other", .id = 3});
    scene::RenderWorldSnapshot world;
    world.sections = {section(target, 0), section(other, 1)};
    world.sections.front().primitive = 17;
    // The editor picks synchronously. Hold its input here to test which
    // identity survives reconciliation after the physical row is reused.
    auto          held = std::make_shared<scene::RenderWorldSnapshot const>(world);
    std::weak_ptr lifetime = held;
    std::ranges::reverse(world.sections);
    auto const resolve = [&](scene::EntityId expected) {
        ASSERT_FALSE(lifetime.expired());
        ASSERT_NE(world.sections.front().id, target);
        std::optional<unsigned> primitive;
        auto const              picked = pick(*held, &primitive);
        EXPECT_EQ(picked, target);
        EXPECT_EQ(primitive, 17U);
        editor::SceneDocumentState state;
        state.select(picked);
        state.reconcile(document);
        EXPECT_EQ(state.primary(), expected);
    };
    EXPECT_EQ(pick(world), target);
    resolve(target);
    ASSERT_TRUE(document.erase(target));
    auto const replacement = document.insert({.name = "replacement", .id = 5});
    world.sections = {section(replacement, 0)};
    EXPECT_EQ(pick(world), replacement);
    resolve(0U);
    held.reset();
    EXPECT_TRUE(lifetime.expired());
}

namespace {
namespace chart = test::chart;
constexpr float point_error = .00002F;

void check_chart_pick(scene::RenderWorldSnapshot const& world, chart::Probe const& probe, scene::EntityId entity, unsigned primitive,
                      float z) {
    SCOPED_TRACE(probe.name);
    constexpr DirectX::XMFLOAT2 viewport{chart::width, chart::height};
    DirectX::XMFLOAT2 const     pixel{static_cast<float>(chart::width / 2 + probe.x32), static_cast<float>(chart::height / 2 - probe.y32)};
    std::optional<unsigned>     picked_primitive = ~0U;
    DirectX::XMFLOAT3           position{};
    EXPECT_EQ(editor::pick_object(world, world.camera, pixel.x, pixel.y, viewport.x, viewport.y, &picked_primitive, &position), entity);
    if (entity) {
        EXPECT_EQ(picked_primitive, primitive);
        EXPECT_NEAR(position.x, probe.x32 / 32.F, point_error);
        EXPECT_NEAR(position.y, probe.y32 / 32.F, point_error);
        EXPECT_NEAR(position.z, z, point_error);
    } else {
        EXPECT_FALSE(picked_primitive);
    }

    constexpr float fallback_distance = 6.F;
    bool            surface = false;
    auto const      target = editor::placement_target(world, world.camera, pixel, viewport, fallback_distance, surface);
    EXPECT_EQ(surface, entity != 0);
    EXPECT_NEAR(target.x, probe.x32 / 32.F, point_error);
    EXPECT_NEAR(target.y, probe.y32 / 32.F, point_error);
    EXPECT_NEAR(target.z, entity ? z : chart::camera_z + fallback_distance, point_error);
}
}

TEST(EditorViewportPicking, PosedGltfCutoutSelectionAndPlacement) {
    test::TestDirectory temp;
    chart::Fixture      fixture(temp.path());

    constexpr scene::EntityId behind = 999;
    constexpr unsigned        behind_primitive = 3;
    constexpr float           behind_z = 1.F;
    auto                      back_mesh = std::make_shared<assets::MeshAsset>();
    back_mesh->vertices = {
        {.position = {-4, -2, behind_z}}, {.position = {-4, 2, behind_z}}, {.position = {4, 2, behind_z}}, {.position = {4, -2, behind_z}}};
    back_mesh->indices = {0, 1, 2, 0, 2, 3};
    back_mesh->min = {-4, -2, behind_z};
    back_mesh->max = {4, 2, behind_z};
    scene::EvaluatedStaticMeshSection background{.mesh = back_mesh,
                                                 .transform = {},
                                                 .material = {},
                                                 .bounds = {back_mesh->min, back_mesh->max},
                                                 .id = behind,
                                                 .primitive = behind_primitive};
    DirectX::XMStoreFloat4x4(&background.transform, DirectX::XMMatrixIdentity());

    auto const check_chart = [&](scene::RenderWorldSnapshot world, std::span<chart::Probe const> probes) {
        ASSERT_EQ(world.sections.size(), 1U);
        ASSERT_EQ(world.sections.front().id, fixture.entity);
        ASSERT_FLOAT_EQ(world.sections.front().material.alpha_cutoff, .5F);
        for (auto const& probe : probes) {
            check_chart_pick(world, probe, probe.covered ? fixture.entity : 0U, 0U, probe.z);
        }

        world.sections.push_back(background);
        for (auto const& probe : probes) {
            check_chart_pick(world, probe, probe.covered ? fixture.entity : behind, probe.covered ? 0U : behind_primitive,
                             probe.covered ? probe.z : behind_z);
        }
    };

    auto const bind_world = fixture.evaluate(0.F);
    ASSERT_NO_FATAL_FAILURE(check_chart(bind_world, chart::rest));
    auto const posed_world = fixture.evaluate(1.F);
    ASSERT_NO_FATAL_FAILURE(check_chart(posed_world, chart::posed));
    ASSERT_NO_FATAL_FAILURE(check_chart(bind_world, chart::rest));

    auto opened_bind = bind_world;
    opened_bind.sections.front().material.alpha_cutoff = 0.F;
    check_chart_pick(opened_bind, chart::rest.back(), fixture.entity, 0U, 0.F);

    // Every posed probe lies inside an authored triangle. Opening the mask
    // recovers the known hit point at the two pixels that selected through it.
    auto opened = posed_world;
    opened.sections.front().material.alpha_cutoff = 0.F;
    for (auto const& probe : chart::posed) {
        if (!probe.covered) {
            check_chart_pick(opened, probe, fixture.entity, 0U, probe.z);
        }
    }

    ASSERT_NO_FATAL_FAILURE(check_chart(fixture.evaluate(0.F), chart::rest));
    ASSERT_NO_FATAL_FAILURE(check_chart(posed_world, chart::posed));

    // Both first probes pass vertex coverage. Their transformed UV1 reads
    // are (2,1) and (3,3). UV0 would select column 1 for both.
    chart::Fixture textured(temp.path() / "Paint", "chart.gltf", false, 3U);
    for (unsigned hole : {3U, 2U}) {
        SCOPED_TRACE(hole);
        auto refreshed = hole == 3 ? textured.evaluate(1.F) : textured.reimport_cutout(hole);
        refreshed.sections.push_back(background);
        for (auto const& probe : chart::posed) {
            bool const covered = probe.covered && hole != 2 + probe.triangle;
            check_chart_pick(refreshed, probe, covered ? textured.entity : behind, covered ? 0U : behind_primitive,
                             covered ? probe.z : behind_z);
        }
    }
}

namespace {

using namespace renderer;
using DirectX::XMFLOAT3;

void expect_point(XMFLOAT3 actual, XMFLOAT3 expected) {
    EXPECT_NEAR(actual.x, expected.x, point_error);
    EXPECT_NEAR(actual.y, expected.y, point_error);
    EXPECT_NEAR(actual.z, expected.z, point_error);
}

// Parent the reopened mesh and its skeleton before starting the existing
// animation player. Child shear followed by a signed parent scale gives
// (s*(x-y/2)+1/4, y, x/2+y/4+2z+1/8). All probes stay on pixel centers.
void place_chart(chart::Fixture& fixture, float sign) {
    auto                         graph = fixture.graph();
    std::vector<scene::EntityId> roots;
    for (auto id : graph.entities()) {
        if (!graph.record(id).parent) {
            roots.push_back(id);
        }
    }
    auto const parent = graph.insert({.position = {.25F, 0, .125F},
                                      .id = scene::allocate_entity_id(graph),
                                      .local_basis = {sign, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1}});
    auto const shear = graph.insert({.id = scene::allocate_entity_id(graph),
                                     .parent = parent,
                                     .local_basis = {1, 0, .25F, 0, -.5F, 1, .125F, 0, 0, 0, 1, 0, 0, 0, 0, 1}});
    for (auto id : roots) {
        auto record = graph.record(id);
        record.parent = shear;
        graph.replace(std::move(record));
    }
    fixture.database.replace(fixture.scene_id, assets::SceneAsset{std::move(graph)});
}

void check_corners(scene::EvaluatedStaticMeshSection const& row, float sign) {
    ASSERT_TRUE(row.mesh && row.mesh->deformation_active);
    ASSERT_EQ(row.mesh->vertices.size(), 6U);
    ASSERT_EQ(row.mesh->indices.size(), 6U);
    // Hand transformed A,C,B and A,D,C at 1 s. The two sides of the
    // mirrored seam must carry the same deformation at shared points.
    XMFLOAT3 const a{.25F, -1, -1.375F}, b{.25F + sign * 3.25F, -1, 1.25F}, c{.25F + sign * 1.5F, 1, 2.375F},
        d{.25F - sign * 1.75F, 1, -.25F};
    std::array const expected{a, c, b, a, d, c};
    auto const       transform = DirectX::XMLoadFloat4x4(&row.transform);
    XMFLOAT3         displacement;
    DirectX::XMStoreFloat3(&displacement, DirectX::XMVector3TransformNormal(DirectX::XMVectorSet(1, 2, 0, 0), transform));
    expect_point(displacement, {0, 2, 1});
    for (unsigned i = 0; i < expected.size(); ++i) {
        auto const& v = row.mesh->vertices.at(row.mesh->indices[i]);
        XMFLOAT3    world;
        DirectX::XMStoreFloat3(&world, DirectX::XMVector3TransformCoord(DirectX::XMLoadFloat3(&v.position), transform));
        expect_point(world, expected[i]);
        EXPECT_TRUE(world.x >= row.bounds.min.x && world.x <= row.bounds.max.x && world.y >= row.bounds.min.y &&
                    world.y <= row.bounds.max.y && world.z >= row.bounds.min.z && world.z <= row.bounds.max.z);
    }
}

std::array<chart::Probe, 4> placed_probes(int sign) {
    // The same eighths of the same corners as chart::posed, now in World.
    auto            probes = chart::posed;
    constexpr float z[]{1.203125F, 1.578125F, -.578125F, -.625F};
    for (unsigned i = 0; i < probes.size(); ++i) {
        probes[i].x32 = 8 + sign * (probes[i].x32 - probes[i].y32 / 2);
        probes[i].z = z[i];
    }
    return probes;
}

void check_primary(Renderer& view, scene::RenderWorldSnapshot const& world, chart::Fixture const& fixture,
                   std::span<chart::Probe const> probes, float sign, test::PrimaryCase provider) {
    SCOPED_TRACE(provider.label);
    auto const capture = [&](Output output) {
        auto frame = geometry_fixture_options(output);
        provider.apply(frame);
        view.draw(world.camera, frame);
        auto const& plan = view.frame_plan();
        EXPECT_TRUE(plan.available() && provider.matches(plan) && plan.fallback_reasons().empty());
        EXPECT_FALSE(plan.executes(Stage::Lighting) || plan.executes(Stage::Shadow));
        return view.capture_linear(output);
    };
    auto const triangles = capture(Output::TriangleIdentity);
    auto const ids = view.capture_surface_ids();
    auto const depth = view.capture_linear(Output::Depth);
    auto const hits =
        provider.primary_visibility == scene::PrimaryVisibility::Raster ? view.capture_source_hits() : std::vector<Renderer::SourceHit>{};
    auto const positions = capture(Output::WorldPosition);
    auto const normals = capture(Output::VertexNormal);
    auto const geometric = capture(Output::GeometricNormal);
    auto const tangents = capture(Output::Tangent);
    auto const uv = capture(Output::Uv0);
    // Vertex normals retain the source -Z. Solve N dot T = 0 for
    // both transformed chart axes. The posed face plane instead follows
    // the cross product of C-A and B-A, oriented to the authored side.
    double worst = 0, position_error = 0, depth_error = 0;
    for (auto const& p : probes) {
        SCOPED_TRACE(p.name);
        auto const pixel = p.pixel();
        auto const at = pixel * 4;
        EXPECT_EQ(ids.pixels.at(pixel), p.covered ? fixture.entity : 0U);
        EXPECT_EQ(triangles.pixels.at(at), p.covered ? 1.F : 0.F);
        double const expected = p.covered ? (p.z - chart::camera_z - chart::near_z) / (chart::far_z - chart::near_z) : 1.;
        depth_error = std::max(depth_error, std::abs(depth.pixels.at(at) - expected));
        EXPECT_NEAR(depth.pixels.at(at), expected, .00002);
        if (!p.covered) {
            continue;
        }
        if (provider.primary_visibility == scene::PrimaryVisibility::Raster) {
            EXPECT_EQ(hits.at(pixel).front_face, sign > 0);
            EXPECT_EQ(hits.at(pixel).triangle, p.triangle);
        }
        ASSERT_EQ(triangles.pixels.at(at + 1), float(p.triangle));
        EXPECT_EQ(triangles.pixels.at(at + 2), 0.F);
        auto const face = assets::canonical_triangle(*fixture.mesh().canonical, 0, static_cast<unsigned>(triangles.pixels.at(at + 1)));
        EXPECT_EQ(face.face, p.triangle);
        EXPECT_EQ(face.corners, (p.triangle ? std::array{3U, 5U, 4U} : std::array{0U, 2U, 1U}));
        auto const check = [&](auto const& image, unsigned c, double value) {
            auto const actual = image.pixels.at(at + c);
            worst = std::max(worst, std::abs(actual - value));
            EXPECT_NEAR(actual, value, .002) << c;
        };
        auto const axis = [&](auto const& image, double x, double y, double z) {
            auto const length = std::hypot(x, y, z);
            check(image, 0, x / length);
            check(image, 1, y / length);
            check(image, 2, z / length);
        };
        std::array const point{p.x32 / 32., p.y32 / 32., double(p.z)};
        for (unsigned c = 0; c < 3; ++c) {
            auto const value = positions.pixels.at(at + c);
            position_error = std::max(position_error, std::abs(value - point[c]));
            EXPECT_NEAR(value, point[c], .002);
        }
        check(uv, 0, .875);
        check(uv, 1, p.triangle ? .75 : .25);
        axis(normals, sign, 1, -2);
        axis(geometric, sign * 21, 33, -26);
        if (p.triangle) {
            axis(tangents, -sign * .5, 1, .25);
        } else {
            axis(tangents, sign, 0, .5);
        }
        EXPECT_EQ(tangents.pixels.at(at + 3), p.triangle ? sign : -sign);
    }
    std::cout << std::format("{} sign={} attribute error={} position error (m)={} depth error={}\n", provider.label, sign, worst,
                             position_error, depth_error);
}

void check_segments(Renderer& view, scene::RenderWorldSnapshot const& world, std::span<chart::Probe const> probes) {
    auto const& row = world.sections.front();
    auto const  publication = view.geometry_publication();
    // Native ACB / ADC order. Geometry sees even the masked triangles.
    constexpr DirectX::XMFLOAT2 weights[]{{.25F, .625F}, {.125F, .75F}, {.125F, .125F}, {.25F, .125F}};
    for (unsigned i = 0; i < probes.size(); ++i) {
        auto const& p = probes[i];
        SCOPED_TRACE(p.name);
        XMFLOAT3 const start{p.x32 / 32.F, p.y32 / 32.F, -3.5F};
        for (bool through : {false, true}) {
            XMFLOAT3 const end{start.x, start.y, p.z + (through ? 1.F : -1.F) / 32};
            auto const     source = view.project_source(publication, row.surface_key(), start, end);
            ASSERT_EQ(source.status, through ? ProjectionStatus::Unique : ProjectionStatus::Miss);
            if (through) {
                EXPECT_EQ(source.source_triangle, p.triangle);
                EXPECT_NEAR(source.barycentrics.x, weights[i].x, point_error);
                EXPECT_NEAR(source.barycentrics.y, weights[i].y, point_error);
                expect_point(source.position_m, {start.x, start.y, p.z});
            }
            auto const shadow = view.trace_shadow_segment(start, end, publication);
            bool const blocked = through && p.covered;
            EXPECT_EQ(shadow.status, blocked ? ShadowSegmentStatus::Blocked : ShadowSegmentStatus::Clear);
            if (blocked) {
                EXPECT_EQ(shadow.entity, row.id);
                EXPECT_EQ(shadow.source_triangle, p.triangle);
            }
        }
        check_chart_pick(world, p, p.covered ? row.id : 0U, 0, p.z);
    }
}

}

TEST(EditorViewportGpu, AffinePosedChart) {
    test::TestDirectory temp;
    graphics::Device    device(test::validation());
    Renderer            view(device, test::shader_assets());
    view.resize(chart::width, chart::height);
    for (int sign : {1, -1}) {
        SCOPED_TRACE(sign);
        chart::Fixture fixture(temp.path() / (sign == 1 ? "positive" : "negative"));
        place_chart(fixture, static_cast<float>(sign));
        auto world = fixture.evaluate(1);
        ASSERT_EQ(world.sections.size(), 1U);
        ASSERT_EQ(world.sections.front().id, fixture.entity);
        ASSERT_NO_FATAL_FAILURE(check_corners(world.sections.front(), static_cast<float>(sign)));
        auto const probes = placed_probes(sign);
        view.set_world(world, true);
        ASSERT_NO_FATAL_FAILURE(check_segments(view, world, probes));
        for (auto provider : test::primary_cases) {
            ASSERT_NO_FATAL_FAILURE(check_primary(view, world, fixture, probes, static_cast<float>(sign), provider));
        }
        // The covered probes are 4.70 and 5.08 m from the near plane.
        // Comparing the unconverted mesh distances (2.35 and 2.54)
        // against the plane at 3.5 m would select the wrong surface.
        auto plane = section(999, 0);
        plane.transform._11 = plane.transform._22 = 8;
        world.sections.push_back(plane);
        for (bool open : {false, true}) {
            // Opening the mask exposes two chart points in front of the
            // plane. The plane still hides the two more distant points.
            world.sections.front().material.alpha_cutoff = open ? 0.F : .5F;
            test::publish(view, world, true);
            for (auto provider : test::primary_cases) {
                auto frame = geometry_fixture_options(Output::TriangleIdentity);
                provider.apply(frame);
                view.draw(world.camera, frame);
                ASSERT_TRUE(provider.matches(view.frame_plan()) && view.frame_plan().fallback_reasons().empty());
                auto const ids = view.capture_surface_ids();
                for (auto const& p : probes) {
                    auto const winner = open && p.z < 0 ? fixture.entity : plane.id;
                    EXPECT_EQ(ids.pixels.at(p.pixel()), winner);
                }
            }
            for (auto const& p : probes) {
                bool const front = open && p.z < 0;
                check_chart_pick(world, p, front ? fixture.entity : plane.id, 0, front ? p.z : 0);
            }
        }
    }
}

// A long thin face can have a well-defined hit even when the two long
// edges have indistinguishable squared lengths and dot product in float.
static scene::RenderWorldSnapshot thin_cutout() {
    auto world = test::world();
    world.lights.clear();
    world.camera = test::chart::probe_camera();
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 65.F / 2048.F;
    auto            mesh = std::make_shared<assets::MeshAsset>();
    constexpr float h = 1.F / 512.F;
    mesh->vertices = {{.position = {-8, 0, 0}, .normal = {0, 0, -1}, .color = {1, 1, 1, .5F}},
                      {.position = {8, h, 0}, .normal = {0, 0, -1}, .color = {1, 1, 1, 1}},
                      {.position = {8, -h, 0}, .normal = {0, 0, -1}, .color = {1, 1, 1, 0}}};
    mesh->indices = {0, 1, 2};
    mesh->min = {-8, -h, 0};
    mesh->max = {8, h, 0};
    auto& strip = world.sections.emplace_back(section(20, 0));
    strip.mesh = mesh;
    strip.bounds = world.bounds = {mesh->min, mesh->max};
    strip.material.alpha_cutoff = .5F;
    return world;
}

TEST(EditorViewportPicking, ThinCutoutRetainsBarycentricCoverage) {
    auto       world = thin_cutout();
    auto const sample = [&](float y) { return editor::pick_object(world, world.camera, 32, y, 65, 65); };
    // At x=0 the A weight is 1/2. At y=+/-h/4 the B weight
    // is 3/8 or 1/8, giving alpha .625 and .375 respectively.
    EXPECT_EQ(sample(31), 20U);
    EXPECT_EQ(sample(33), 0U);
    world.sections.front().material.alpha_cutoff = .25F;
    EXPECT_EQ(sample(33), 20U);
    world.sections.front().material.alpha_cutoff = 0.F;
    EXPECT_EQ(sample(31), 20U);
    EXPECT_EQ(sample(33), 20U);
}

TEST(EditorViewportGpu, ThinCutoutCoverage) {
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(65, 65);
    auto const world = thin_cutout();
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        auto frame = renderer::geometry_fixture_options(renderer::Output::SurfaceId);
        provider.apply(frame);
        view.set_interactive_world(world, frame);
        view.draw(world.camera, frame);
        ASSERT_TRUE(provider.matches(view.frame_plan()));
        auto const ids = view.capture_surface_ids();
        EXPECT_EQ(ids.pixels.at(31 * 65 + 32), 20U);
        EXPECT_EQ(ids.pixels.at(33 * 65 + 32), 0U);
    }
}

TEST(EditorViewportPicking, MaskFilterSelectsTheCoveredPrimitive) {
    using namespace tajs;
    scene::RenderWorldSnapshot world;
    world.sections = {section(10, 0), section(20, -1)};
    auto& front = world.sections.back();
    front.primitive = 2;
    front.material.alpha_cutoff = .4F;
    auto& binding = front.material.base_color_texture;
    binding.image = two_texel_mask();
    auto const check = [&](float u, scene::EntityId expected) {
        SCOPED_TRACE(u);
        front.mesh = triangle(-1, {u, .5F});
        std::optional<unsigned> primitive;
        EXPECT_EQ(pick(world, &primitive), expected);
        EXPECT_EQ(primitive, expected == 10 ? 0U : 2U);
    };

    // At u=.49, alpha is 0 for point sampling and 2*.49-.5=.48 for linear.
    binding.sampling.minification = assets::TextureFilter::Nearest;
    check(.49F, 20);
    binding.sampling.minification = assets::TextureFilter::Linear;
    binding.sampling.magnification = assets::TextureFilter::Nearest;
    check(.49F, 10);
    check(.5F, 20);
    check(1.F, 10);
    binding.address_u = assets::TextureAddress::Clamp;
    check(1.F, 20);
    binding.address_u = assets::TextureAddress::Mirror;
    // Choose the texel before reflecting. At -0.5 the index is -1, mirrored to 0.
    check(-.5F, 10);
    check(-.51F, 20);
    binding.transform.offset[0] = -.25F;
    check(.74F, 10);
    check(.76F, 20);
}

TEST(EditorViewportGpu, MaskPickingMatchesRasterAndSoftwareRays) {
    using namespace tajs;
    using namespace DirectX;
    graphics::Device device(test::validation());
    auto             world = test::world();
    world.lights.clear();
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2.F;
    world.camera.far_distance_m = 30.F;
    for (auto id : {10U, 20U}) {
        auto& panel = world.sections.emplace_back(test::section(id, assets::PrimitiveKind::Plane));
        XMStoreFloat4x4(&panel.transform, XMMatrixScaling(2, 1, 2) * XMMatrixRotationX(-XM_PIDIV2));
        test::set_translation(panel, {0, 0, id == 10 ? 1.F : 0.F});
        panel.bounds = test::bounds(panel);
        panel.material.unlit = true;
    }
    world.bounds = {{-1, -1, -.01F}, {1, 1, 1.01F}};
    auto& mask = world.sections.back().material;
    mask.alpha_cutoff = .4F;
    auto&      binding = mask.base_color_texture;
    auto const check = [&](assets::TextureFilter filter, unsigned left, unsigned right) {
        SCOPED_TRACE(static_cast<int>(filter));
        binding.sampling.magnification = filter;
        check_mask_picking(device, world, left, right);
    };

    // u=31.5/64 and 32.5/64 straddle the nearest boundary. Both linear alphas exceed .4.
    binding.image = two_texel_mask();
    check(assets::TextureFilter::Nearest, 10, 20);
    // Shift both ray slots away from their surface rows. Looking up the
    // foreground mask by slot would instead read the opaque backing.
    auto shifted = world;
    auto camera_only = world.sections.front();
    camera_only.id = 30;
    camera_only.readers = {.camera = true, .caster = false, .rays = false};
    test::set_translation(camera_only, {0, 0, 2.F});
    camera_only.bounds = test::bounds(camera_only);
    shifted.sections.insert(shifted.sections.begin(), camera_only);
    shifted.bounds.max.z = 2.01F;
    check_mask_picking(device, shifted, 10, 20);
    check(assets::TextureFilter::Linear, 20, 20);

    // Shift the left pixel onto the exact nearest boundary. Its alpha equals the cutoff.
    binding.address_u = assets::TextureAddress::Clamp;
    binding.transform.offset[0] = 0.5F / 64;
    mask.opacity = mask.alpha_cutoff = .5F;
    check(assets::TextureFilter::Nearest, 20, 20);
    binding.transform.offset[0] = 0;
    mask.opacity = 1;

    // Only row 7 is opaque. In shader precision 0.7f * 10 rounds to 7 before floor.
    platform::RgbaImage rows{.width = 1, .height = 10, .pixels = std::vector<std::uint8_t>(40)};
    rows.pixels[7 * 4 + 3] = 255;
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded = platform::encode_texture_png(rows);
    binding.image = image;
    binding.transform.scale[1] = 0;
    binding.transform.offset[1] = .7F;
    check(assets::TextureFilter::Nearest, 20, 20);

    // Keep the mask opaque at both probes. Only the oriented side can expose the backing.
    auto& panel = world.sections.back();
    panel.authored_outward_normals = false;
    for (float scale : {2.F, -2.F}) {
        SCOPED_TRACE(scale);
        for (bool reverse : {false, true}) {
            SCOPED_TRACE(reverse);
            XMStoreFloat4x4(&panel.transform, XMMatrixScaling(scale, 1, 2) * XMMatrixRotationX(reverse ? XM_PIDIV2 : -XM_PIDIV2));
            panel.bounds = test::bounds(panel);
            mask.double_sided = false;
            auto const expected = reverse ? 10U : 20U;
            check(assets::TextureFilter::Nearest, expected, expected);
            mask.double_sided = true;
            check(assets::TextureFilter::Nearest, 20, 20);
        }
    }
    mask.double_sided = false;
    panel.authored_outward_normals = true;
    check(assets::TextureFilter::Nearest, 20, 20);
    mask.null_interface = true;
    check(assets::TextureFilter::Nearest, 10, 10);
}

TEST(EditorViewportPicking, HiddenCastersShareDisplacementBudget) {
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    auto panel = test::section(20, assets::PrimitiveKind::Plane);
    ASSERT_EQ(panel.mesh->vertices.size(), 4U);
    panel.transform = {2, 0, 0, 0, 0, 0, -1, 0, 0, 2, 0, 0, 0, 0, 0, 1};
    panel.bounds = test::bounds(panel);
    panel.material.bump_texture.image = test::texel({255, 0, 0, 255});
    panel.material.displacement_steps = 6;
    panel.material.bump_scale = .5F;
    world.sections.push_back(panel);
    // Six splits produce a 65 by 65 grid. Fill one view with distinct
    // products. Only the last request must fall back to the source plane.
    constexpr auto bytes = 65 * 65 * sizeof(assets::MeshVertex) + 64 * 64 * 6 * sizeof(unsigned);
    constexpr auto count = (64U << 20U) / bytes;
    panel.readers.camera = false;
    for (unsigned i = 0; i < count; ++i) {
        ++panel.id;
        panel.material.bump_scale = 1 + .001F * i;
        world.sections.push_back(panel);
    }
    renderer::MeshDisplacementCache::Snapshot products;
    for (bool first : {true, false, true}) {
        if (products) {
            std::swap(world.sections.front(), world.sections.back());
        }
        auto staged = world;
        auto next = renderer::MeshDisplacementCache::evaluate(staged, products);
        ASSERT_TRUE(next);
        ASSERT_EQ(next->status().derived_bytes, count * bytes);
        ASSERT_TRUE(staged.sections.front().displaced);
        ASSERT_FALSE(staged.sections.back().displaced);
        if (products) {
            // The previous view made the opposite admission decision.
            DirectX::XMFLOAT3 point{};
            EXPECT_EQ(editor::pick_object({world, products}, world.camera, 32, 24, 65, 49, nullptr, &point), 20U);
            EXPECT_NEAR(point.z, first ? -.5F : 0.F, .0001F);
        }
        products = std::move(next);
    }
}

TEST(EditorViewportGpu, DisplacedMaskSelectionAndPlacement) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned side = 64, y = 20;
    view.resize(side, side);
    auto world = test::world();
    world.lights.clear();
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2;
    world.camera.near_distance_m = 1;
    world.camera.far_distance_m = 16;
    world.bounds = {{-1, -1, -1}, {1, 1, 1}};
    // The backing covers x in [-.75, .25]. Only the right half of
    // the moving plane survives the mask. Both are front facing.
    for (bool moving : {false, true}) {
        auto& row = world.sections.emplace_back(test::section(moving ? 20 : 10, assets::PrimitiveKind::Plane));
        row.primitive = moving ? 5 : 3;
        row.transform = {moving ? 2.F : 1.F, 0, 0, 0, 0, 0, -1, 0, 0, 2, 0, 0, moving ? 0.F : -.25F, 0, moving ? 0.F : .25F, 1};
        row.bounds = test::bounds(row);
    }
    auto&      panel = world.sections.back();
    auto const original = panel.mesh;
    auto&      m = panel.material;
    m.alpha_cutoff = .5F;
    m.base_color_texture.image = two_texel_mask();
    m.base_color_texture.sampling.magnification = assets::TextureFilter::Nearest;
    m.bump_scale = .5F;
    m.bump_texture.image = test::texel({51, 0, 0, 255});
    m.bump_texture.color_space = assets::TextureColorSpace::Linear;
    auto const check = [&](unsigned steps, bool recessed, float z, bool displaced) {
        SCOPED_TRACE(std::format("steps={} recessed={} z={}", steps, recessed, z));
        m.displacement_steps = float(steps);
        m.recessed_displacement = recessed;
        auto const previous = view.displacement_products();
        auto const source = panel.mesh;
        auto const height = m.bump_texture.image;
        view.set_world(world, true);
        EXPECT_EQ(bool(view.displacement_products()), steps != 0);
        EXPECT_EQ(view.mesh_displacement().requested_sections, steps ? 1U : 0U);
        EXPECT_EQ(view.mesh_displacement().displaced_sections, displaced ? 1U : 0U);
        for (auto provider : test::primary_cases) {
            SCOPED_TRACE(provider.label);
            // The editor can already hold the next World while the viewport
            // still displays the last publication. Neither may override an edit.
            editor::PickWorld input{world, provider.primary_visibility == scene::PrimaryVisibility::Raster ? view.displacement_products()
                                                                                                           : previous};
            auto              frame = geometry_fixture_options(Output::WorldPosition);
            provider.apply(frame);
            view.draw(world.camera, frame);
            ASSERT_TRUE(provider.matches(view.frame_plan()) && view.frame_plan().fallback_reasons().empty());
            auto const ids = view.capture_surface_ids();
            auto const positions = view.capture_linear(Output::WorldPosition);
            for (unsigned x : {22U, 37U, 53U}) {
                SCOPED_TRACE(x);
                bool const     moving = x == 53 || (x == 37 && z < .25F);
                unsigned const id = moving ? 20 : 10;
                float const    depth = moving ? z : .25F;
                auto const     pixel = side * y + x;
                EXPECT_EQ(ids.pixels.at(pixel), id);
                EXPECT_NEAR(positions.pixels.at(pixel * 4 + 2), depth, .0001F);
                std::optional<unsigned> slot;
                DirectX::XMFLOAT3       point{};
                EXPECT_EQ(editor::pick_object(input, world.camera, float(x), y, side, side, &slot, &point), id);
                EXPECT_EQ(slot, moving ? 5U : 3U);
                EXPECT_NEAR(point.z, depth, .0001F);
                bool       hit = false;
                auto const placed = editor::placement_target(input, world.camera, {float(x), y}, {side, side}, 2, hit);
                EXPECT_TRUE(hit);
                EXPECT_NEAR(placed.z, depth, .0001F);
                EXPECT_NEAR(placed.x, (x + .5F) / 32 - 1, .0001F);
            }
        }
        // Isolate each layer, including the hidden part of the panel.
        for (unsigned x : {22U, 37U, 53U}) {
            auto const segment = [&](float at) {
                float const u = (x + .5F) / 32 - 1, v = 1 - (y + .5F) / 32;
                return view.trace_shadow_segment({u, v, at - .01F}, {u, v, at + .01F});
            };
            EXPECT_EQ(segment(.25F).status, x == 53 ? ShadowSegmentStatus::Clear : ShadowSegmentStatus::Blocked);
            auto const layer = segment(z);
            if (m.base_color_texture.image) {
                EXPECT_EQ(layer.status, ShadowSegmentStatus::Incomplete);
                EXPECT_EQ(layer.omission, ShadowOmission::AlphaCoverage);
            } else {
                EXPECT_EQ(layer.status, x == 22 ? ShadowSegmentStatus::Clear : ShadowSegmentStatus::Blocked);
            }
            if (displaced) {
                EXPECT_EQ(segment(0).status, ShadowSegmentStatus::Clear);
            }
        }
        EXPECT_EQ(panel.mesh, source);
        EXPECT_FALSE(panel.displaced);
        EXPECT_EQ(m.bump_texture.image, height);
    };
    // Hide the caster only from the camera. Along -Z it can shadow
    // the white backing only before the recess crosses z=.25.
    auto const shadow = [&](bool recessed) {
        auto  scene = world;
        auto& caster = scene.sections.back();
        caster.readers.camera = false;
        caster.material.double_sided = true;
        caster.material.displacement_steps = 2;
        caster.material.recessed_displacement = recessed;
        auto& receiver = scene.sections.front();
        receiver.casts_shadows = false;
        receiver.material.base_color = {1, 1, 1};
        receiver.material.metallic = receiver.material.specular_factor = 0;
        scene.lights = test::world().lights;
        auto& light = scene.lights.front().properties;
        light.direction = {0, 0, -1};
        light.intensity = std::numbers::pi_v<float>;
        light.color = {1, 1, 1};
        light.shadows = true;
        view.set_world(scene, true);
        for (auto technique : {Technique::Off, Technique::Hard, Technique::RayTraced}) {
            SCOPED_TRACE(std::format("shadow={} recessed={}", int(technique), recessed));
            FrameOptions frame{.technique = technique, .ambient_occlusion = false, .specular_indirect = scene::SpecularIndirect::Off};
            frame.diffuse_indirect = scene::DiffuseIndirect::Off;
            frame.direct_specular = frame.environment_lighting = false;
            view.draw(scene.camera, frame);
            auto const& plan = view.frame_plan();
            ASSERT_TRUE(plan.available() && plan.fallback_reasons().empty());
            if (technique != Technique::Off) {
                ASSERT_EQ(plan.visibility.effective,
                          technique == Technique::Hard ? FrameProvider::HardShadows : FrameProvider::RayTracedShadows);
            }
            auto const image = view.capture_linear();
            EXPECT_NEAR(image.pixels.at((side * y + 22) * 4), 1.F, .002F);
            EXPECT_NEAR(image.pixels.at((side * y + 37) * 4), recessed || technique == Technique::Off ? 1.F : 0.F, .002F);
        }
    };
    shadow(false);
    shadow(true);
    check(0, true, 0, false);
    check(2, false, -.1F, true);
    check(2, true, .4F, true);
    check(2, false, -.1F, true);
    m.bump_texture.image = test::texel({204, 0, 0, 255});
    check(2, true, .1F, true);
    m.bump_texture.image = test::texel({51, 0, 0, 255});
    // A linear vertex alpha ramp has the same .5 boundary and can be
    // resolved by the finite CPU diagnostic without a texture lookup.
    auto ramp = std::make_shared<assets::MeshAsset>(*original);
    for (auto& vertex : ramp->vertices) {
        vertex.color.w = vertex.uv.x;
    }
    panel.mesh = ramp;
    m.base_color_texture = {};
    check(2, true, .4F, true);
    m.bump_texture.image.reset();
    check(2, true, 0, false);
}

TEST(EditorViewportGpu, MaskGlassAndPaintAcrossMipPromotions) {
    using namespace renderer;
    using test::material_trial::Texel;
    using test::material_trial::texture;
    constexpr unsigned        side = 256, y = 73;
    constexpr unsigned        chain_bytes = 4U * ((4U * side * side - 1U) / 3U);
    constexpr scene::EntityId leaf_id = 10, glass_id = 20, wall_id = 30;
    auto                      world = test::world();
    world.lights.clear();
    world.environment.strength = 0;
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2.F;
    world.camera.near_distance_m = 1;
    world.camera.far_distance_m = 33;
    auto const panel = [&](scene::EntityId id, float width, float x, float z) -> assets::SurfaceMaterial& {
        auto& row = world.sections.emplace_back(test::section(id, assets::PrimitiveKind::Plane));
        row.transform = {width, 0, 0, 0, 0, 0, -1, 0, 0, 2, 0, 0, x, 0, z, 1};
        row.bounds = test::bounds(row);
        row.material.base_color = {1, 1, 1};
        return row.material;
    };
    auto& wall = panel(wall_id, 2, 0, 2);
    wall.unlit = true;
    auto& paint = wall.base_color_texture;
    paint.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    paint.image = texture(side, [](unsigned x, unsigned) {
        constexpr std::array columns{Texel{255, 0, 0, 255}, Texel{0, 0, 255, 255}, Texel{0, 255, 0, 255}, Texel{255, 255, 255, 255}};
        return columns[x % 4];
    });
    auto& glass = panel(glass_id, 1, -.5F, 1);
    glass.transmission = glass.index_of_refraction = 1;
    glass.roughness = 0;
    auto& leaf = panel(leaf_id, 2, 0, 0);
    leaf.unlit = true;
    leaf.alpha_cutoff = .75F;
    auto& mask = leaf.base_color_texture;
    mask.transform.offset[0] = .25F;
    mask.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    // Columns 95 and 96 land in separate mip-one texels. Either average fails the cutoff.
    mask.image =
        texture(side, [](unsigned x, unsigned) { return Texel{0, 255, 255, static_cast<std::uint8_t>(x == 95 || x == 96 ? 255 : 0)}; });
    world.bounds = {{-1, -1, -.01F}, {1, 1, 2.01F}};

    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(side, side);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .specular_indirect = scene::SpecularIndirect::Off};
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.material_mip_upload_kib = 1;
    view.set_interactive_world(world, frame);
    auto const first_hits = [&] {
        auto const ids = view.capture_surface_ids();
        auto const probe = [&](unsigned x, scene::EntityId expected, float z) {
            SCOPED_TRACE(x);
            DirectX::XMFLOAT3 position{};
            EXPECT_EQ(editor::pick_object(world, world.camera, static_cast<float>(x), y, side, side, nullptr, &position), expected);
            EXPECT_NEAR(position.z, z, .00002F);
            EXPECT_EQ(ids.pixels.at(y * side + x), expected);
        };
        // u=(x+.5)/256. The 64-column shift swaps leaf and hole at 32 and 96.
        // Glass only spans the left half, so 194 directly exposes the wall.
        probe(32, leaf_id, 0);
        probe(96, glass_id, 1);
        probe(194, wall_id, 2);
    };
    using RGB = std::array<float, 3>;
    auto const colors = [&](RGB through, RGB exposed) {
        auto const image = view.capture_linear();
        auto const probe = [&](unsigned x, RGB expected) {
            for (unsigned c = 0; c < 3; ++c) {
                EXPECT_NEAR(image.pixels.at((y * side + x) * 4 + c), expected[c], .003F) << x << " channel " << c;
            }
        };
        probe(32, {0, 1, 1});
        probe(96, through);
        probe(194, exposed);
    };
    // A linear half rounds to sRGB 188, which decodes to .502886. Allow
    // sampler and target rounding. Each wrong level differs by at least .49.
    constexpr float      mid = .502886F;
    constexpr std::array through{RGB{1, 0, 0}, RGB{mid, 0, mid}, RGB{mid, mid, mid}};
    constexpr std::array exposed{RGB{0, 1, 0}, RGB{mid, 1, mid}, RGB{mid, mid, mid}};
    for (unsigned mip : {2U, 1U, 0U}) {
        SCOPED_TRACE(mip);
        frame.material_mip_upload_kib = 1;
        view.draw(world.camera, frame);
        auto const& plan = view.frame_plan();
        ASSERT_TRUE(test::visibility_buffer.matches(plan));
        ASSERT_TRUE(plan.executes(Stage::ViewLayers));
        ASSERT_TRUE(includes(plan.pass(Stage::ViewLayers).writes, FrameProduct::SurfaceId));
        ASSERT_FALSE(plan.full_material_reader);
        EXPECT_EQ(view.material_mips().pinned, 1U);
        EXPECT_EQ(view.material_mips().pinned_bytes, chain_bytes);
        ASSERT_EQ(view.material_mips().streamed, 1U);
        ASSERT_EQ(view.material_mips().resident_mip, mip);
        EXPECT_EQ(view.material_mips().requested_mip, 0U);
        first_hits();
        colors(through[mip], exposed[mip]);
        if (mip != 0) {
            frame.material_mip_upload_kib = mip == 2 ? 64U : 256U;
            view.prepare(world.camera, frame);
            ASSERT_EQ(view.material_mips().pending, 1U);
            device.wait_idle();
        }
    }

    // Composable software primary excludes glass and adds it back in raster.
    // The path denoiser's first-hit guides trace the boundary itself.
    test::software_primary.apply(frame);
    frame.path_transport = frame.reference_denoise = true;
    frame.reference_samples = 1;
    view.set_interactive_world(world, frame);
    for (unsigned bounces : {1U, 2U}) {
        SCOPED_TRACE(bounces);
        frame.reference_bounces = bounces;
        view.draw(world.camera, frame);
        auto const& plan = view.frame_plan();
        ASSERT_TRUE(test::software_primary.matches(plan));
        ASSERT_TRUE(plan.executes(Stage::Surface));
        ASSERT_TRUE(includes(plan.pass(Stage::Surface).reads, FrameProduct::RayScene));
        ASSERT_TRUE(includes(plan.pass(Stage::Surface).writes, FrameProduct::SurfaceId));
        ASSERT_FALSE(plan.executes(Stage::ViewLayers));
        ASSERT_TRUE(plan.executes(Stage::Reference));
        ASSERT_FALSE(plan.path_uses_surface());
        ASSERT_EQ(plan.effective.reference_bounces, bounces);
        ASSERT_EQ(plan.full_material_reader, Stage::Surface);
        EXPECT_EQ(view.material_mips().pinned, 2U);
        EXPECT_EQ(view.material_mips().pinned_bytes, 2U * chain_bytes);
        EXPECT_EQ(view.material_mips().streamed, 0U);
        first_hits();
        // Linear readback uses the raw path history. The unlit colors are
        // immediate except behind glass, where a second hit is required.
        // Matched indices give unit transmission straight to the red column.
        colors(bounces == 1 ? RGB{} : through[0], exposed[0]);
    }
}

TEST(EditorViewportPicking, PointAndLineCoverage) { point_and_line_coverage(); }

TEST(EditorViewportPicking, TerrainAndFoliage) { terrain_and_foliage_picking(); }

TEST(EditorViewportPicking, VisibleTerrainOwnerAndCapturedTarget) {
    scene::RenderWorldSnapshot world;
    world.sections = {section(20, 1.F), section(10, -1.F)};
    scene::Camera                       camera{.position = {0, 0, -6}};
    DirectX::XMFLOAT3                   point{};
    std::unordered_set<scene::EntityId> editable{10, 20};
    auto const                          hit = [&](std::span<scene::EvaluatedStaticMeshSection const> surfaces = {}) {
        return editor::pick_terrain(world, camera, {32, 24}, {65, 49}, editable, surfaces, point);
    };
    EXPECT_EQ(hit(), 10U);
    EXPECT_NEAR(point.z, -1.F, .001F);
    // A locked stroke cannot jump to the near independent terrain or paint the obscured region.
    editable.erase(10);
    EXPECT_EQ(hit(), 0U);
    editable.insert(10);
    world.sections.push_back(section(30, -2.F));
    EXPECT_EQ(hit(), 0U);
    world.sections.pop_back();
    // Fill uses the frozen uncut surface, even where nothing remains in the displayed mesh.
    world.sections.pop_back();
    EXPECT_EQ(hit(), 20U);
    auto const restored = section(10, -1.F);
    EXPECT_EQ(hit(std::span(&restored, 1)), 10U);
}

TEST(EditorViewportPicking, ReflectedGizmo) { reflected_gizmo(); }

TEST(EditorViewportPicking, CameraNavigation) {
    using namespace tajs;
    using namespace DirectX;
    scene::Camera camera;
    camera.position = {0, 0, -6};
    camera.yaw = camera.pitch = 0;
    auto speed = editor::scroll_camera(camera, 4, 4, 0, true);
    EXPECT_FLOAT_EQ(speed, 8);
    EXPECT_FLOAT_EQ(camera.position.z, -6);
    EXPECT_FLOAT_EQ(editor::scroll_camera(camera, speed, 0, -4, true), 4);
    editor::scroll_camera(camera, speed, 1, 0, false);
    EXPECT_FLOAT_EQ(camera.position.z, -5);
    editor::scroll_camera(camera, speed, 0, -1, false);
    EXPECT_FLOAT_EQ(camera.position.z, -6);
    editor::scroll_camera(camera, speed, 0, .5F, false);
    editor::scroll_camera(camera, speed, -.5F, 0, false);
    EXPECT_FLOAT_EQ(camera.position.z, -6);
    XMFLOAT3 const pivot{2, 1, 0};
    auto const     initial = XMVector3TransformCoord(XMLoadFloat3(&pivot), camera.view());
    editor::orbit_camera(camera, pivot, .6F, .25F);
    EXPECT_NE(camera.position.x, 0);
    auto const rotated = XMVector3TransformCoord(XMLoadFloat3(&pivot), camera.view());
    EXPECT_LT(XMVectorGetX(XMVector3Length(XMVectorSubtract(rotated, initial))), 1e-4F);
}
