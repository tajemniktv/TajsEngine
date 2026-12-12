#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include "engine/assets/terrain.h"
#include "engine/scene/authoring.h"
#include "engine/scene/world_cells.h"

#include <array>
#include <chrono>
#include <limits>
#include <thread>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using Status = ShadowSegmentStatus;
using DirectX::XMFLOAT3;
constexpr XMFLOAT3          receiver{.1F, .2F, -3};
constexpr XMFLOAT3          emitter{.1F, .2F, 3};
constexpr ShadowPublication published{7, 42};

TEST(RendererShadowSegment, AcceptedBlockerSurvivesEarlierUncertainty) {
    auto caster = test::section(1);
    caster.primitive = 6;
    auto uncertain = caster;
    uncertain.id = 2;
    uncertain.material.alpha_blend = true;
    uncertain.material.opacity = .45F;
    test::set_translation(uncertain, {0, 0, -1.5F});
    auto const       blas = build_ray_blas(caster.mesh->vertices, caster.mesh->indices);
    std::array const placements{RayInstanceInput{blas, caster.transform, caster.id},
                                RayInstanceInput{blas, uncertain.transform, uncertain.id}};
    RayAcceleration  acceleration;
    acceleration.set_instances(placements);
    std::array        sections{caster, uncertain};
    ShadowSegmentView view{published, &acceleration, sections};
    for (auto const& ends : {std::array{receiver, emitter}, std::array{emitter, receiver}}) {
        auto const hit = view.trace(ends[0], ends[1], published);
        ASSERT_EQ(hit.status, Status::Blocked);
        EXPECT_EQ(hit.publication, published);
        EXPECT_EQ(hit.entity, 1U);
        EXPECT_EQ(hit.primitive, 6U);
        EXPECT_TRUE(hit.source_triangle.has_value());
    }
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -2.5F}).status, Status::Clear);
    auto const alpha = view.trace(receiver, {.1F, .2F, -.75F});
    ASSERT_EQ(alpha.status, Status::Incomplete);
    EXPECT_EQ(alpha.entity, 2U);
    EXPECT_EQ(alpha.omission, ShadowOmission::AlphaCoverage);
    auto& material = sections[1].material;
    material.alpha_blend = false;
    material.alpha_cutoff = .5F;
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -.75F}).status, Status::Clear);
    material.base_color_texture.image = std::make_shared<assets::ImageAsset const>();
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -.75F}).status, Status::Incomplete);
    material.null_interface = true;
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -.75F}).status, Status::Clear);
}

TEST(RendererShadowSegment, BoundsAndCoarseGeometry) {
    auto section = test::section(3);
    section.bounds = test::bounds(section);
    RayAcceleration  acceleration;
    RayInstanceInput placement{.blas = {}, .local_to_world = section.transform, .key = section.id};
    acceleration.set_instances(std::span(&placement, 1));
    ShadowSegmentView view{published, &acceleration, std::span(&section, 1)};
    auto const        missing = view.trace(receiver, emitter);
    ASSERT_EQ(missing.status, Status::Incomplete);
    EXPECT_EQ(missing.omission, ShadowOmission::MissingTriangles);
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -1}).status, Status::Clear);
    section.bounds.min.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -1}).status, Status::Incomplete);
    section.bounds = test::bounds(section);
    auto terrain = std::make_shared<assets::TerrainChunkGeometry>();
    terrain->levels = {{assets::primitive_mesh(assets::PrimitiveKind::Plane)}, {section.mesh}};
    section.terrain_lods = terrain;
    placement.blas = build_ray_blas(section.mesh->vertices, section.mesh->indices);
    acceleration.set_instances(std::span(&placement, 1));
    auto const coarse = view.trace(receiver, emitter);
    ASSERT_EQ(coarse.status, Status::Incomplete);
    EXPECT_EQ(coarse.omission, ShadowOmission::CoarseGeometry);
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -1}).status, Status::Clear);
    section.terrain_lods.reset();
    section.static_mesh_lod = 1U;
    EXPECT_EQ(view.trace(receiver, emitter).omission, ShadowOmission::CoarseGeometry);
    section.casts_shadows = false;
    EXPECT_EQ(view.trace(receiver, emitter).status, Status::Clear);
}

TEST(RendererShadowSegmentHardware, BackgroundBuildPublishesOnlyCurrentSources) {
    using namespace std::chrono_literals;
    graphics::Device device(false, test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    auto             settings = scene::RenderSettings{.ray_build_method = scene::RayBuildMethod::BinnedSah,
                                                      .ray_traversal = scene::RayTraversalMethod::Wide4,
                                                      .async_software_blas = true,
                                                      .shadow_method = scene::ShadowMethod::Hybrid};
    Renderer         viewer(device, test::shader_assets(), resources, settings.descriptor_binding, RendererLifetime::WaitForIdle,
                            settings.ray_geometry_mode, settings.ray_build());
    viewer.resize(48, 32);
    auto frame = frame_options(settings);
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    auto place = [&](scene::EntityId id, assets::PrimitiveKind primitive, float x) {
        world.sections = {test::section(id, primitive)};
        test::set_translation(world.sections.front(), {x, 0, 0});
        world.bounds = world.sections.front().bounds = test::bounds(world.sections.front());
        return viewer.set_interactive_world(world, frame);
    };
    auto const initial = place(11, assets::PrimitiveKind::Sphere, 0.F);
    EXPECT_EQ(initial.ray_blas_pending, 1U);
    EXPECT_FALSE(initial.ray_blas_uploaded);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).status, Status::Unavailable);
    auto await_atlas = [&] {
        auto const deadline = std::chrono::steady_clock::now() + 10s;
        while (std::chrono::steady_clock::now() < deadline) {
            auto const uploads = viewer.set_interactive_world(world, frame);
            if (uploads.ray_atlas_pending) {
                EXPECT_EQ(uploads.ray_blas_pending, 0U);
                EXPECT_FALSE(uploads.ray_blas_uploaded);
                EXPECT_TRUE(viewer.ray_build_pending());
                EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).status, Status::Unavailable);
                return true;
            }
            std::this_thread::yield();
        }
        return false;
    };
    ASSERT_TRUE(await_atlas());
    auto const old = viewer.shadow_publication();
    // The replacement and the first publication must not share a ticket.
    auto const replaced = place(12, assets::PrimitiveKind::Box, 0.F);
    EXPECT_EQ(replaced.ray_blas_pending, 1U);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter, old).status, Status::Stale);
    ASSERT_TRUE(await_atlas());
    auto const pending = viewer.shadow_publication();
    // Resolve transforms at publication even when the atlas was queued earlier.
    static_cast<void>(place(12, assets::PrimitiveKind::Box, 2.F));
    auto const deadline = std::chrono::steady_clock::now() + 10s;
    while (viewer.ray_build_pending() && std::chrono::steady_clock::now() < deadline) {
        viewer.prepare(world.camera, frame);
        std::this_thread::yield();
    }
    ASSERT_FALSE(viewer.ray_build_pending());
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter, pending).status, Status::Stale);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).status, Status::Clear);
    auto const hit = viewer.trace_shadow_segment({2, 0, -3}, {2, 0, 3});
    EXPECT_EQ(hit.status, Status::Blocked);
    EXPECT_EQ(hit.entity, 12U);
    auto const moved = place(12, assets::PrimitiveKind::Box, 0.F);
    EXPECT_EQ(moved.ray_blas_builds, 0U);
    EXPECT_TRUE(moved.ray_tlas_refitted);
    EXPECT_FALSE(viewer.ray_build_pending());
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).status, Status::Blocked);
    ASSERT_EQ(place(13, assets::PrimitiveKind::Cylinder, 0.F).ray_blas_pending, 1U);
    ASSERT_TRUE(await_atlas());
    // An explicit reference view must be complete before its first draw.
    frame.output = Output::PathReference;
    viewer.prepare(world.camera, frame);
    EXPECT_FALSE(viewer.ray_build_pending());
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).entity, 13U);
    // Another view with a different traversal can reuse the same CPU build,
    // but must never read a wide GPU atlas as the requested binary layout.
    settings.ray_traversal = scene::RayTraversalMethod::Binary;
    Renderer   exact(device, test::shader_assets(), resources, settings.descriptor_binding, RendererLifetime::WaitForIdle,
                     settings.ray_geometry_mode, settings.ray_build());
    auto const packing = exact.set_interactive_world(world, frame_options(settings));
    EXPECT_EQ(packing.ray_blas_pending, 0U);
    EXPECT_TRUE(packing.ray_atlas_pending);
    EXPECT_FALSE(packing.ray_blas_uploaded);
    auto const sync = exact.set_world(world, true);
    EXPECT_TRUE(sync.ray_atlas_background);
    EXPECT_FALSE(sync.ray_atlas_pending);
    EXPECT_EQ(sync.ray_blas_builds, 0U);
    EXPECT_TRUE(sync.ray_blas_uploaded);
    EXPECT_FALSE(exact.ray_build_pending());
    EXPECT_EQ(exact.trace_shadow_segment(receiver, emitter).entity, 13U);
}

TEST(RendererShadowSegmentHardware, PublicationLifetime) {
    graphics::Device device(false, test::validation());
    Renderer         viewer(device, test::shader_assets());
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).status, Status::Unprepared);
    auto world = test::world();
    world.sections.push_back(test::section(1));
    test::publish(viewer, world, true);
    auto const revision = viewer.shadow_publication();
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, receiver).status, Status::InvalidSegment);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, {0, std::numeric_limits<float>::infinity(), 0}).status, Status::InvalidSegment);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter, revision).status, Status::Blocked);
    auto other = revision;
    ++other.renderer_id;
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter, other).status, Status::Stale);
    world.sections.front().casts_shadows = false;
    test::publish(viewer, world, false);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter, revision).status, Status::Stale);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).status, Status::Unavailable);
    test::publish(viewer, world, true);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).status, Status::Clear);

    scene::SceneDocument  level;
    assets::AssetDatabase db;
    auto const            terrain = scene::create_entity(level, db, scene::EntityTemplate::Terrain, {});
    // A standalone terrain joins the cell index when its first neighbour is added.
    scene::add_terrain_region(level, db, terrain, 1, 0);
    auto const tree =
        db.create("Tree", assets::StaticMeshAsset{.primitives = {{.mesh = assets::primitive_mesh(assets::PrimitiveKind::Box)}},
                                                  .slots = {{.name = "Trunk", .material = {}, .id = {}, .source_key = {}}}});
    auto const id = level.next_entity_id++;
    level.foliage.push_back({.id = id, .terrain = terrain, .mesh = tree, .scale = 4.F});
    auto streamed = scene::extract_render_world(level, db);
    ASSERT_TRUE(scene::stream_render_cells(streamed, {}, 0U));
    // A merged proxy can be resident while the source cell and its trees are excluded.
    auto proxy = test::section(terrain);
    proxy.static_mesh_lod = 1U;
    proxy.bounds = test::bounds(proxy);
    streamed.sections.push_back(proxy);
    viewer.set_world(streamed, true);
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).omission, ShadowOmission::CoarseGeometry);
    auto const omitted = viewer.trace_shadow_segment({0, 1, -3}, {0, 1, 3});
    EXPECT_EQ(omitted.status, Status::Incomplete);
    EXPECT_EQ(omitted.omission, ShadowOmission::ExcludedCell);
    EXPECT_EQ(omitted.entity, id);
    EXPECT_EQ(viewer.trace_shadow_segment({0, 4, -3}, {0, 4, 3}).status, Status::Clear);
    ASSERT_TRUE(scene::stream_render_cells(streamed, {}));
    viewer.set_world(streamed, true);
    EXPECT_EQ(viewer.trace_shadow_segment({0, 1, -3}, {0, 1, 3}).status, Status::Blocked);
}
} // namespace
