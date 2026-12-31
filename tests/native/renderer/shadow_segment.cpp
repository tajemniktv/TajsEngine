#include "tests/support/graphics.h"
#include "tests/support/posed_chart.h"
#include "tests/support/render_fixture.h"

#include "engine/assets/canonical_mesh.h"
#include "engine/assets/terrain.h"
#include "engine/renderer/geometry/geometry_correspondence.h"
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
constexpr std::array        single_row{0U};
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
    auto camera = test::section(3);
    camera.readers = {.camera = true, .caster = false, .rays = false};
    std::array        sections{camera, caster, uncertain};
    std::array const  ray_rows{1U, 2U};
    ShadowSegmentView view{published, &acceleration, sections, ray_rows};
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
    auto& material = sections[2].material;
    material.alpha_blend = false;
    material.alpha_cutoff = .5F;
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -.75F}).status, Status::Clear);
    material.base_color_texture.image = std::make_shared<assets::ImageAsset const>();
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -.75F}).status, Status::Incomplete);
    material.null_interface = true;
    EXPECT_EQ(view.trace(receiver, {.1F, .2F, -.75F}).status, Status::Clear);
}

TEST(RendererShadowSegment, NonSurfaceIndicesCannotIdentifyATriangle) {
    for (auto topology : {assets::MeshTopology::Points, assets::MeshTopology::Lines}) {
        auto input = std::make_shared<assets::MeshAsset>();
        input->topology = topology;
        input->vertices.resize(4);
        input->indices = {0, 1, 2, 3};
        auto section = test::section(9);
        section.mesh = input;
        EXPECT_EQ(exact_triangle_prefix(section), 0U);
        EXPECT_THROW((void)triangle_correspondence(section, 0), std::out_of_range);
    }
}

TEST(RendererShadowSegment, MixedPageNeedsAnExactBlocker) {
    // Both triangles cover the segment. The proxy at z=-1 is closer to
    // the receiver, while only the far triangle maps to a source triangle.
    auto mesh = std::make_shared<assets::MeshAsset>();
    for (float z : {1.F, -1.F}) {
        for (auto position : {XMFLOAT3{-1, -1, z}, XMFLOAT3{1, -1, z}, XMFLOAT3{0, 1, z}}) {
            assets::MeshVertex vertex;
            vertex.position = position;
            vertex.normal = {0, 0, 1};
            mesh->vertices.push_back(vertex);
        }
    }
    mesh->min = {-1, -1, -1};
    mesh->max = {1, 1, 1};
    mesh->indices = {0, 1, 2, 3, 4, 5};
    auto section = test::section(9);
    section.mesh = mesh;
    section.primitive = 4;
    section.mesh_page = 1;
    section.material.double_sided = true;
    section.bounds = test::bounds(section);
    section.source_triangles = std::make_shared<std::vector<unsigned> const>(std::vector<unsigned>{37U, ~0U});
    RayInstanceInput const placement{build_ray_blas(mesh->vertices, mesh->indices), section.transform, section.id};
    RayAcceleration        acceleration;
    acceleration.set_instances(std::span(&placement, 1));
    ShadowSegmentView          view{published, &acceleration, std::span(&section, 1), single_row};
    SourceProjectionView const projection{published, &acceleration, std::span(&section, 1), single_row};
    auto                       key = section.surface_key();
    key.page = 3;
    EXPECT_EQ(projection.project(published, key, receiver, emitter).status, ProjectionStatus::Incomplete);
    auto const mixed = section.source_triangles;
    section.source_triangles = std::make_shared<std::vector<unsigned> const>(std::vector<unsigned>{37U, 15U});
    auto const unique = projection.project(published, key, receiver, {.1F, .2F, 0});
    ASSERT_EQ(unique.status, ProjectionStatus::Unique);
    EXPECT_EQ(unique.source_triangle, 15U);
    EXPECT_NEAR(unique.position_m.z, -1.F, 1e-6F);
    EXPECT_EQ(projection.project(published, key, receiver, emitter).status, ProjectionStatus::Ambiguous);
    EXPECT_EQ(projection.project(published, key, receiver, {.1F, .2F, -2}).status, ProjectionStatus::Miss);
    EXPECT_EQ(projection.project(published, key, receiver, receiver).status, ProjectionStatus::Invalid);
    EXPECT_EQ(projection.project({7, 41}, key, receiver, emitter).status, ProjectionStatus::Stale);
    ++key.foliage_owner;
    EXPECT_EQ(projection.project(published, key, receiver, emitter).status, ProjectionStatus::Unavailable);
    section.source_triangles = mixed;
    EXPECT_EQ(exact_triangle_prefix(section), 1U);
    auto const exact = triangle_correspondence(section, 0);
    EXPECT_EQ(exact.source_triangle, 37U);
    EXPECT_FALSE(triangle_correspondence(section, 1).source_triangle);
    auto other = section;
    other.mesh_page = 7;
    EXPECT_EQ(triangle_correspondence(other, 0).surface, exact.surface);
    ++other.primitive;
    EXPECT_NE(triangle_correspondence(other, 0).surface, exact.surface);
    EXPECT_THROW((void)triangle_correspondence(section, 2), std::out_of_range);
    auto const proxy = view.trace(receiver, {.1F, .2F, 0}, published);
    ASSERT_EQ(proxy.status, Status::Incomplete);
    EXPECT_EQ(proxy.omission, ShadowOmission::CoarseGeometry);
    EXPECT_EQ(proxy.entity, section.id);
    EXPECT_EQ(proxy.primitive, section.primitive);
    EXPECT_FALSE(proxy.source_triangle.has_value());

    for (auto const& ends : {std::array{receiver, emitter}, std::array{emitter, receiver}}) {
        auto const hit = view.trace(ends[0], ends[1], published);
        ASSERT_EQ(hit.status, Status::Blocked);
        EXPECT_EQ(hit.entity, section.id);
        EXPECT_EQ(hit.primitive, section.primitive);
        EXPECT_EQ(hit.source_triangle, 37U);
    }
}

TEST(RendererShadowSegment, BoundsAndCoarseGeometry) {
    auto section = test::section(3);
    section.bounds = test::bounds(section);
    RayAcceleration  acceleration;
    RayInstanceInput placement{.blas = {}, .local_to_world = section.transform, .key = section.id};
    acceleration.set_instances(std::span(&placement, 1));
    ShadowSegmentView view{published, &acceleration, std::span(&section, 1), single_row};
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
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    auto             settings = scene::RenderSettings{.ray_build_method = scene::RayBuildMethod::BinnedSah,
                                                      .ray_traversal = scene::RayTraversalMethod::Wide4,
                                                      .async_software_blas = true,
                                                      .shadow_method = scene::ShadowSource::RayTraced};
    Renderer         viewer(device, test::shader_assets(), resources, RendererLifetime::WaitForIdle, settings.ray_geometry_mode,
                            settings.ray_build());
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
    select_frame_output(frame, Output::PathReference);
    viewer.prepare(world.camera, frame);
    EXPECT_FALSE(viewer.ray_build_pending());
    EXPECT_EQ(viewer.trace_shadow_segment(receiver, emitter).entity, 13U);
    // Another view with a different traversal can reuse the same CPU build,
    // but must never read a wide GPU atlas as the requested binary layout.
    settings.ray_traversal = scene::RayTraversalMethod::Binary;
    Renderer   exact(device, test::shader_assets(), resources, RendererLifetime::WaitForIdle, settings.ray_geometry_mode,
                     settings.ray_build());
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
    graphics::Device device(test::validation());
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

TEST(RendererShadowSegmentHardware, ReopenedGltfPosedChartCoverage) {
    namespace chart = test::chart;
    test::TestDirectory temp;
    chart::Fixture      fixture(temp.path());
    graphics::Device    device(test::validation());
    Renderer            viewer(device, test::shader_assets());
    viewer.resize(chart::width, chart::height);
    auto const& mesh = fixture.mesh();
    ASSERT_TRUE(mesh.canonical);
    auto const point = [](chart::Probe const& probe, float z) { return XMFLOAT3{probe.x32 / 32.F, probe.y32 / 32.F, z}; };
    auto const check_blocker = [&](ShadowSegmentResult const& hit, chart::Probe const& probe) {
        ASSERT_EQ(hit.status, Status::Blocked);
        EXPECT_EQ(hit.omission, ShadowOmission::None);
        EXPECT_EQ(hit.entity, fixture.entity);
        ASSERT_EQ(hit.primitive, 0U);
        ASSERT_EQ(hit.source_triangle, probe.triangle);
        auto const face = assets::canonical_triangle(*mesh.canonical, hit.primitive, *hit.source_triangle);
        EXPECT_EQ(face.face, probe.triangle);
        auto const first_corner = probe.triangle * 3U;
        EXPECT_EQ(face.corners, (std::array{first_corner, first_corner + 2U, first_corner + 1U}));
    };
    auto const check_probe = [&](chart::Probe const& probe, ShadowPublication publication, bool covered) {
        SCOPED_TRACE(probe.name);
        auto const start = point(probe, -1.F);
        // The endpoints straddle the authored intersection by 1/32 m.
        auto const before = viewer.trace_shadow_segment(start, point(probe, probe.z - 1.F / 32.F), publication);
        EXPECT_EQ(before.status, Status::Clear);
        EXPECT_EQ(before.publication, publication);
        auto const through = viewer.trace_shadow_segment(start, point(probe, probe.z + 1.F / 32.F), publication);
        EXPECT_EQ(through.publication, publication);
        if (covered) {
            ASSERT_NO_FATAL_FAILURE(check_blocker(through, probe));
        } else {
            EXPECT_EQ(through.status, Status::Clear);
            EXPECT_EQ(through.omission, ShadowOmission::None);
            EXPECT_FALSE(through.source_triangle.has_value());
        }
    };

    auto const bind = fixture.evaluate(0.F);
    static_cast<void>(viewer.set_world(bind, true));
    auto const bind_publication = viewer.shadow_publication();
    auto const bind_revision = viewer.world_revision();
    for (auto const& probe : chart::rest) {
        ASSERT_NO_FATAL_FAILURE(check_probe(probe, bind_publication, probe.covered));
    }

    auto posed = fixture.evaluate(1.F);
    ASSERT_EQ(posed.sections.size(), 1U);
    auto& material = posed.sections.front().material;
    ASSERT_EQ(material.alpha_cutoff, .5F);
    ASSERT_TRUE(material.double_sided);
    static_cast<void>(viewer.set_world(posed, true));
    auto const pose_publication = viewer.shadow_publication();
    auto const pose_revision = viewer.world_revision();
    EXPECT_EQ(pose_revision.world, bind_revision.world);
    EXPECT_EQ(pose_revision.generation, bind_revision.generation);
    EXPECT_GT(pose_revision.revision, bind_revision.revision);
    EXPECT_GT(pose_publication.scene_revision, bind_publication.scene_revision);
    auto const& moved = chart::posed.front();
    auto const  stale = viewer.trace_shadow_segment(point(moved, -1.F), point(moved, 1.F), bind_publication);
    EXPECT_EQ(stale.status, Status::Stale);
    EXPECT_EQ(stale.publication, pose_publication);
    for (auto const& probe : chart::posed) {
        ASSERT_NO_FATAL_FAILURE(check_probe(probe, pose_publication, probe.covered));
    }

    // A lower cutoff reveals both gaps at the same posed intersections.
    auto opened = posed;
    opened.sections.front().material.alpha_cutoff = .125F;
    static_cast<void>(viewer.set_world(std::move(opened), true));
    auto const open_publication = viewer.shadow_publication();
    for (auto const& probe : chart::posed) {
        ASSERT_NO_FATAL_FAILURE(check_probe(probe, open_publication, true));
    }

    // Native front normals point toward -Z. Shadow segments run from the
    // receiver toward the light, so only a light on that side is blocked.
    material.double_sided = false;
    static_cast<void>(viewer.set_world(std::move(posed), true));
    auto const single_sided_publication = viewer.shadow_publication();
    auto const back = viewer.trace_shadow_segment(point(moved, -1.F), point(moved, 1.F), single_sided_publication);
    EXPECT_EQ(back.status, Status::Clear);
    auto const front = viewer.trace_shadow_segment(point(moved, 1.F), point(moved, -1.F), single_sided_publication);
    ASSERT_NO_FATAL_FAILURE(check_blocker(front, moved));
}
} // namespace
