#include "tests/support/mesh_grid.h"
#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/render_fixture.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/geometry/geometry_inventory.h"
#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/assets/mesh_detail.h"
#include "engine/assets/virtual_geometry_product.h"
#include "engine/platform/image.h"
#include "engine/scene/geometry_fixture.h"
#include <fstream>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>

namespace {
using namespace tajs;
using test::require;

using test::grid;

TEST(RendererMeshLod, SurfaceRequirementsFollowEachPlacementOfASharedMesh) {
    using namespace renderer;
    auto world = test::world();
    auto mesh = grid(64);
    for (unsigned id = 1; id <= 9; ++id) {
        auto& row = world.sections.emplace_back(test::section(id));
        row.mesh = mesh;
        row.bounds = test::bounds(row);
    }
    auto& rows = world.sections;
    rows[1].material.alpha_cutoff = .5F;
    rows[2].material.alpha_blend = true;
    rows[3].material.transmission = .8F;
    rows[4].material.diffuse_transmission = .2F;
    rows[5].material.interface_ior = 1.5F;
    rows[6].material.medium_interface = true;
    rows[7].material.null_interface = true;
    rows[8].material.hair = true;
    GeometryRouting rejected;
    ASSERT_TRUE(mesh_lod_candidate(rows.front(), &rejected));
    for (std::size_t i = 1; i < rows.size(); ++i)
        EXPECT_FALSE(mesh_lod_candidate(rows[i], &rejected)) << i;
    EXPECT_EQ(rejected.material, rows.size() - 1);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.static_mesh_lod_error_pixels = 64.F;
    MeshLodCache cache;
    auto         selection = cache.select(world, world.camera, 640, 480, frame);
    ASSERT_EQ(selection.choices.size(), rows.size());
    ASSERT_TRUE(selection.choices.front().mesh);
    auto stale = world;
    stale.sections.front().material.alpha_cutoff = .5F;
    EXPECT_THROW(apply_mesh_lods(stale, selection.choices), std::invalid_argument);
    apply_mesh_lods(world, selection.choices);
    for (std::size_t i = 1; i < rows.size(); ++i) {
        EXPECT_EQ(rows[i].mesh, mesh);
        EXPECT_EQ(rows[i].id, i + 1);
        EXPECT_FALSE(rows[i].mesh_clusters);
        EXPECT_FALSE(rows[i].static_mesh_lod);
    }
}

TEST(RendererMeshLod, ProjectionBoundsRadialMotionAtViewportCorner) {
    auto camera = test::world().camera;
    camera.projection_kind = scene::CameraProjection::Perspective;
    camera.vertical_fov_degrees = 90.F;
    // At a corner of this square view, a unit axial displacement
    // alone can move both screen axes by 500 pixels at unit depth.
    EXPECT_NEAR(renderer::geometry_focal_pixels(camera, 1000, 1000), std::sqrt(3.F) * 500.F, .01F);
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = camera.orthographic_height_m = 2.F;
    EXPECT_NEAR(renderer::geometry_focal_pixels(camera, 1000, 1000), 500.F, .01F);
}

TEST(RendererMeshLod, ExactSectionsRetainLogicalOwners) {
    auto world = scene::geometry_fixture("geo-grid", 4);
    ASSERT_EQ(world.sections.size(), 4U);
    auto& first = world.sections.front();
    first.mesh = grid(16);
    first.bounds = test::bounds(first);
    auto& last = world.sections.back();
    last.material.alpha_blend = true;
    last.foliage_owner = 33;
    last.mesh_page = 5;
    renderer::FrameOptions frame;
    frame.static_mesh_lod_error_pixels = 2.F;
    renderer::MeshLodCache cache;
    auto                   selection = cache.select(world, world.camera, 640, 480, frame);
    ASSERT_EQ(selection.choices.size(), world.sections.size());
    for (std::size_t i = 0; i < world.sections.size(); ++i) {
        EXPECT_EQ(selection.choices[i].source, world.sections[i].mesh.get());
        EXPECT_EQ(selection.choices[i].key, world.sections[i].surface_key());
    }
    ASSERT_FALSE(selection.choices.back().mesh);
    for (auto change : {0, 1, 2}) {
        auto  stale = world;
        auto& row = stale.sections.back();
        if (change == 0)
            ++row.foliage_owner;
        if (change == 1)
            ++row.mesh_page;
        if (change == 2)
            row.mesh = first.mesh;
        EXPECT_THROW(renderer::apply_mesh_lods(stale, selection.choices), std::invalid_argument);
        EXPECT_EQ(stale.sections.front().mesh, first.mesh);
    }
    auto published = world;
    renderer::apply_mesh_lods(published, selection.choices);
    EXPECT_EQ(published.sections.back().mesh, last.mesh);
    EXPECT_EQ(published.sections.back().surface_key(), last.surface_key());
}

TEST(RendererMeshLod, WholeMeshFallbackKeepsOneCasterAcrossLodChanges) {
    auto world = test::world();
    world.lights.front().properties.shadows = true;
    auto& section = world.sections.emplace_back(test::section(42));
    section.mesh = grid(16);
    section.bounds = test::bounds(section);
    world.camera.position.z = -24.F;
    renderer::FrameOptions frame;
    frame.gpu_geometry = frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    frame.technique = renderer::Technique::Hard;
    // Exercise whole-mesh selection directly. Paged views retain this small mesh.
    renderer::MeshLodCache cache;
    auto                   publish = [&](float error) {
        frame.static_mesh_lod_error_pixels = error;
        auto selection =
            cache.select(world, world.camera, 640, 480, frame, {}, 0.F, false, {.shadow_maps = renderer::maps_shadows(frame.technique)});
        auto view = world;
        renderer::apply_mesh_lods(view, selection.choices);
        return view;
    };
    auto const near_view = publish(.001F);
    auto const far_view = publish(100.F);
    ASSERT_EQ(near_view.sections.size(), 1U);
    auto const& shared = near_view.sections.front();
    EXPECT_TRUE(shared.readers.camera && shared.map_caster());
    EXPECT_FALSE(shared.readers.rays);
    ASSERT_TRUE(shared.mesh_clusters && shared.source_triangles);
    auto const& original = section.mesh->indices;
    ASSERT_EQ(shared.mesh->indices.size(), original.size());
    ASSERT_EQ(shared.source_triangles->size(), original.size() / 3);
    std::vector<bool> visited(original.size() / 3);
    for (std::size_t face = 0; face < visited.size(); ++face) {
        auto const index = shared.source_triangles->at(face);
        ASSERT_LT(index, visited.size());
        ASSERT_FALSE(visited[index]);
        visited[index] = true;
        // Compaction renumbers vertices. Check the ordered corner values,
        // including both UV charts, tangent sign and color.
        for (unsigned corner = 0; corner < 3; ++corner) {
            auto const& actual = shared.mesh->vertices.at(shared.mesh->indices[3 * face + corner]);
            auto const& expected = section.mesh->vertices.at(original[3 * index + corner]);
            ASSERT_EQ(std::memcmp(&actual, &expected, sizeof(assets::MeshVertex)), 0) << face << " corner " << corner;
        }
    }
    ASSERT_EQ(far_view.sections.size(), 2U);
    auto const& caster = far_view.sections.front();
    auto const& reduced = far_view.sections.back();
    EXPECT_TRUE(!caster.readers.camera && caster.map_caster());
    EXPECT_EQ(caster.mesh, section.mesh);
    EXPECT_TRUE(reduced.readers.camera && reduced.casts_shadows);
    EXPECT_FALSE(reduced.map_caster() || reduced.readers.rays);
    EXPECT_NE(reduced.surface_key(), caster.surface_key());
    EXPECT_LT(near_view.sections.back().static_mesh_lod, far_view.sections.back().static_mesh_lod);
    for (bool maps : {false, true}) {
        for (bool rays : {false, true}) {
            for (bool casts : {false, true}) {
                SCOPED_TRACE(std::format("maps={} rays={} casts={}", maps, rays, casts));
                frame.technique = maps ? renderer::Technique::Hard : renderer::Technique::Off;
                section.casts_shadows = casts;
                auto selection = cache.select(world, world.camera, 640, 480, frame, {}, 0.F, false, {.rays = rays, .shadow_maps = maps});
                auto const& choice = selection.choices.at(0);
                ASSERT_NE(choice.mesh.get(), section.mesh.get());
                ASSERT_TRUE(choice.cuts);
                EXPECT_EQ(choice.cuts->shadows == renderer::GeometryCut::Source, maps && casts);
                EXPECT_EQ(choice.cuts->rays == renderer::GeometryCut::Source, rays);
                EXPECT_EQ(choice.row_count(), 1U + unsigned(rays || (maps && casts)));
                auto view = world;
                renderer::apply_mesh_lods(view, selection.choices);
                auto const records = renderer::GeometryRecords{}.stage(view.sections);
                auto const camera = records.rows().back().readers;
                EXPECT_TRUE(camera.camera);
                EXPECT_FALSE(camera.caster || camera.rays);
                if (rays || (maps && casts)) {
                    EXPECT_EQ(view.sections.front().mesh, section.mesh);
                    auto const fixed = records.rows().front().readers;
                    EXPECT_FALSE(fixed.camera);
                    EXPECT_EQ(fixed.rays, rays);
                    EXPECT_EQ(fixed.caster, maps && casts);
                }
            }
        }
    }
    frame.technique = renderer::Technique::Off;
    EXPECT_EQ(publish(100.F).sections.size(), 1U);
    frame.technique = renderer::Technique::Hard;
    section.casts_shadows = false;
    EXPECT_EQ(publish(100.F).sections.size(), 1U);
}

TEST(RendererMeshLod, EveryRouteDeclaresGeometryDemand) {
    using namespace renderer;
    MeshLodCache cache;
    auto         world = test::world();
    auto&        row = world.sections.emplace_back(test::section(42));
    row.mesh = grid(16);
    row.bounds = test::bounds(row);
    world.camera.position.z = -24.F;
    FrameOptions frame;
    for (auto output : {Output::Lighting, Output::PathReference}) {
        frame.output = output;
        auto exact = cache.select(world, world.camera, 640, 480, frame, {}, 0.F, false, {.rays = true});
        ASSERT_TRUE(exact.status.demand);
        auto const& request = *exact.status.demand;
        EXPECT_EQ(request.camera.quality, GeometryQuality::ExactSource);
        EXPECT_EQ(request.rays.quality, GeometryQuality::ExactSource);
        EXPECT_FALSE(request.shadows.active());
        EXPECT_TRUE(exact.choices.empty());
    }
}

TEST(RendererMeshLod, CpuSelectionPreservesIndependentSourceReaders) {
    using namespace renderer;
    MeshLodCache cache;
    auto         world = test::world();
    auto&        row = world.sections.emplace_back(test::section(42));
    row.mesh = grid(16);
    row.bounds = test::bounds(row);
    world.camera.position.z = -24.F;
    FrameOptions frame;
    frame.static_mesh_lod_error_pixels = 100.F;
    auto selected = cache.select(world, world.camera, 640, 480, frame, {}, 0.F, true, {.rays = true, .shadow_maps = true});
    ASSERT_GT(selected.choices.at(0).level, 0U);
    auto view = world;
    apply_mesh_lods(view, selected.choices);
    ASSERT_EQ(view.sections.size(), 2U);
    EXPECT_EQ(view.sections.front().mesh, row.mesh);
    EXPECT_EQ(view.sections.front().readers, (scene::GeometryReaders{false, true, true}));
    EXPECT_NE(view.sections.back().mesh, row.mesh);
    EXPECT_EQ(view.sections.back().readers, (scene::GeometryReaders{true, false, false}));
}

TEST(RendererMeshLod, FixedReadersNeverSpendCameraDetail) {
    auto  world = test::world();
    auto& section = world.sections.emplace_back(test::section(42));
    section.mesh = grid(16);
    section.bounds = test::bounds(section);
    world.camera.position.z = -24.F;
    renderer::FrameOptions frame;
    frame.gpu_geometry = frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    frame.static_mesh_lod_error_pixels = 100.F;
    renderer::MeshLodCache cache;
    for (bool camera : {false, true}) {
        for (bool caster : {false, true}) {
            section.readers = {camera, caster, !caster};
            auto selected = cache.select(world, world.camera, 640, 480, frame, {}, 0.F, false, {.rays = true, .shadow_maps = true});
            auto view = world;
            renderer::apply_mesh_lods(view, selected.choices);
            ASSERT_EQ(view.sections.size(), camera ? 2U : 1U);
            auto const& source = view.sections.front();
            EXPECT_EQ(source.mesh, section.mesh);
            EXPECT_FALSE(source.readers.camera);
            EXPECT_EQ(source.map_caster(), caster);
            EXPECT_EQ(source.readers.rays, !caster);
            if (!camera)
                EXPECT_EQ(selected.status.cluster_instances, 0U);
        }
    }
}

TEST(RendererMeshLod, FixedCutsRejectProxyAndChangedEligibility) {
    using namespace renderer;
    auto  world = test::world();
    auto& row = world.sections.emplace_back(test::section(42));
    row.mesh = grid(16);
    row.bounds = test::bounds(row);
    FrameOptions frame;
    frame.gpu_geometry = frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    frame.mesh_page_budget_kib = 1024;
    frame.static_mesh_lod_error_pixels = 4.F;
    MeshLodCache cache;
    auto select = [&] { return cache.select(world, world.camera, 640, 480, frame, {}, 0.F, false, {.rays = true, .shadow_maps = true}); };
    auto selected = select();
    ASSERT_TRUE(selected.status.demand);
    auto const& demand = *selected.status.demand;
    EXPECT_EQ(demand.camera.error_pixels, 4.F);
    EXPECT_EQ(demand.shadows.priority_group, graphics::MemorySubsystem::Shadows);
    EXPECT_EQ(demand.rays.priority_group, graphics::MemorySubsystem::RayTracing);
    graphics::ResidencyPressure pressure;
    pressure.lower_priority.set();
    EXPECT_TRUE(demand.camera.yield_detail(pressure));
    EXPECT_FALSE(demand.shadows.yield_detail(pressure));
    EXPECT_FALSE(demand.rays.yield_detail(pressure));
    auto published = world;
    apply_mesh_lods(published, selected.choices);
    ASSERT_EQ(published.sections.size(), 1U);
    EXPECT_EQ(published.sections.front().readers, (scene::GeometryReaders{true, true, true}));
    row.static_mesh_lod = 1;
    EXPECT_THROW(select(), std::invalid_argument);
    row.static_mesh_lod = 0;
    row.casts_shadows = false;
    EXPECT_THROW(apply_mesh_lods(world, selected.choices), std::invalid_argument);
}

TEST(RendererMeshLod, GeometryProductTracksTopologyAndAttributesAndRecoversCorruption) {
    test::TestDirectory              dir;
    assets::DerivedDataOptions const cache{.directory = dir.path() / "products"};
    auto                             source = grid();
    auto const                       first = assets::virtual_geometry_product(source, cache);
    auto const                       used = assets::derived_data_usage(cache);
    ASSERT_GT(used, 0U);
    auto renamed = std::make_shared<assets::MeshAsset>(*source);
    renamed->source_mesh_name = "Other owner";
    auto const second = assets::virtual_geometry_product(renamed, cache);
    EXPECT_EQ(assets::derived_data_usage(cache), used);
    EXPECT_EQ(second.mesh->source_mesh_name, renamed->source_mesh_name);
    EXPECT_EQ(second.mesh->indices, first.mesh->indices);
    EXPECT_EQ(second.source_triangles, first.source_triangles);
    EXPECT_TRUE(std::ranges::equal(std::as_bytes(std::span(second.groups)), std::as_bytes(std::span(first.groups))));
    for (auto const& entry : std::filesystem::directory_iterator(cache.directory)) {
        if (entry.is_regular_file() && entry.file_size() == used)
            std::ofstream(entry.path(), std::ios::binary | std::ios::trunc) << "corrupt";
    }
    ASSERT_LT(assets::derived_data_usage(cache), used);
    auto recovered = assets::virtual_geometry_product(source, cache);
    EXPECT_EQ(recovered.mesh->indices, first.mesh->indices);
    EXPECT_EQ(assets::derived_data_usage(cache), used);
    renamed->vertices.front().uv.x += .25F;
    static_cast<void>(assets::virtual_geometry_product(renamed, cache));
    auto const changed = assets::derived_data_usage(cache);
    EXPECT_GT(changed, used);
    std::swap(renamed->indices[1], renamed->indices[2]);
    static_cast<void>(assets::virtual_geometry_product(renamed, cache));
    EXPECT_GT(assets::derived_data_usage(cache), changed);
}

TEST(RendererMeshLod, ThinShellPreservesOpposingFacesUntilTheirFootprintFits) {
    auto const sheet = grid();
    auto       shell = std::make_shared<assets::MeshAsset>(*sheet);
    auto const offset = static_cast<unsigned>(sheet->vertices.size());
    for (auto v : sheet->vertices) {
        v.position.z += .001F;
        v.normal.z = 1.F;
        shell->vertices.push_back(v);
    }
    shell->max.z += .001F;
    for (size_t i = 0; i < sheet->indices.size(); i += 3)
        for (auto j : {0, 2, 1})
            shell->indices.push_back(sheet->indices[i + j] + offset);
    auto const geometry = assets::cook_virtual_geometry(shell);
    auto const sheet_geometry = assets::cook_virtual_geometry(sheet);
    unsigned   mixed = 0;
    for (auto const& group : geometry.groups) {
        if (!group.error_m)
            continue;
        auto indices = std::span(geometry.mesh->indices).subspan(group.first_index, group.index_count);
        auto const [lo, hi] = std::ranges::minmax(indices);
        if (lo < offset && hi >= offset) {
            ++mixed;
            EXPECT_GE(group.error_m, .707F);
        }
    }
    EXPECT_GT(mixed, 0U);
    EXPECT_TRUE(std::ranges::any_of(sheet_geometry.groups, [](auto const& g) { return g.error_m > 0 && g.error_m < .499F; }));
}

TEST(RendererMeshLod, PartitionPreservesCrossPageForest) {
    auto const source = grid(128);
    auto const cooked = assets::cook_virtual_geometry(source);
    auto const result = assets::partition_virtual_geometry(source, cooked, 32);
    ASSERT_GT(result.pages.size(), 1U);
    ASSERT_GT(result.ancestors.size(), 1U);
    auto const& first = result.pages.front();
    for (auto level : {std::uint8_t{0}, first.fallback_level()}) {
        auto mesh = assets::compact_mesh_page(result, 0, level);
        EXPECT_EQ(assets::mesh_geometry_bytes(*mesh), first.bytes(level));
        for (auto const& vertex : mesh->vertices) {
            auto const p = vertex.position;
            ASSERT_TRUE(p.x >= mesh->min.x && p.x <= mesh->max.x && p.y >= mesh->min.y && p.y <= mesh->max.y && p.z >= mesh->min.z &&
                        p.z <= mesh->max.z);
        }
    }

    // Identify each original group by its complete oriented triangle stream.
    // Check the edge to its parent independently of either local numbering.
    using Indices = std::vector<unsigned>;
    auto key = [](std::span<unsigned const> indices, assets::GeometryGroup const& group) {
        auto range = indices.subspan(group.first_index, group.index_count);
        return Indices(range.begin(), range.end());
    };
    std::map<Indices, unsigned> original;
    for (unsigned i = 0; i < cooked.groups.size(); ++i)
        ASSERT_TRUE(original.emplace(key(cooked.mesh->indices, cooked.groups[i]), i).second);
    auto ancestor = [&](unsigned i) { return i == ~0U ? ~0U : original.at(key(result.ancestor_indices, result.ancestors.at(i))); };
    std::set<unsigned> seen;
    for (unsigned i = 0; i < result.ancestors.size(); ++i) {
        auto const id = ancestor(i);
        ASSERT_TRUE(seen.insert(id).second);
        EXPECT_EQ(ancestor(result.ancestors[i].parent), cooked.groups[id].parent);
        EXPECT_EQ(result.ancestors[i].error_m, cooked.groups[id].error_m);
    }
    for (auto const& page : result.pages) {
        auto stream = std::span(result.fine_indices).subspan(page.bounds.first_index, page.bounds.index_count);
        auto group_id = [&](unsigned i) { return original.at(key(stream, page.groups.at(i))); };
        ASSERT_FALSE(page.groups.empty());
        for (unsigned i = 0; i < page.groups.size(); ++i) {
            auto const id = group_id(i);
            ASSERT_TRUE(seen.insert(id).second);
            auto const parent = page.groups[i].parent;
            EXPECT_EQ(parent == ~0U ? ancestor(page.parent) : group_id(parent), cooked.groups[id].parent);
            EXPECT_EQ(page.groups[i].error_m, cooked.groups[id].error_m);
        }
        ASSERT_EQ(page.groups.back().parent, ~0U);
        if (page.fallback_level())
            EXPECT_EQ(page.reductions.back().indices, key(stream, page.groups.back()));
    }
    EXPECT_EQ(seen.size(), cooked.groups.size());
    EXPECT_EQ(result.fine_indices.size() + result.ancestor_indices.size(), cooked.mesh->indices.size());
    auto const denied = assets::partition_virtual_geometry(source, cooked, result.pages.size() - 1);
    EXPECT_EQ(denied.source, source);
    EXPECT_TRUE(denied.pages.empty());
    EXPECT_TRUE(denied.ancestors.empty());
    EXPECT_TRUE(denied.ancestor_indices.empty());
    EXPECT_TRUE(denied.fine_indices.empty());
    auto malformed = cooked;
    malformed.groups.front().parent = 0;
    EXPECT_THROW((void)assets::partition_virtual_geometry(source, malformed, 32), std::invalid_argument);
    malformed.groups.front() = cooked.groups.front();
    malformed.groups.front().first_index = ~0U;
    EXPECT_THROW((void)assets::partition_virtual_geometry(source, malformed, 32), std::invalid_argument);
}

TEST(RendererMeshLod, VirtualGeometryPreservesCoverageAcrossResidencyCuts) {
    auto const  source = grid();
    auto const  geometry = assets::cook_virtual_geometry(source);
    auto const& groups = geometry.groups;
    ASSERT_TRUE(geometry.mesh);
    DirectX::XMFLOAT4 const w{0, 0, 0, 1};
    auto const              exact = assets::select_geometry_cut(geometry, w, 1, 0);
    auto const              roots = assets::select_geometry_cut(geometry, w, 1, 1e6F);
    ASSERT_FALSE(roots.empty());
    ASSERT_LT(roots.size(), exact.size());
    EXPECT_EQ(assets::select_geometry_cut(geometry, {0, 0, 0, 0}, 1, 1e6F), exact);
    std::set<unsigned> faces;
    for (auto leaf : exact) {
        auto const& group = groups[leaf];
        EXPECT_EQ(group.error_m, 0.F);
        for (auto i = group.first_index; i < group.first_index + group.index_count; i += 3) {
            unsigned const face = geometry.source_triangles.at(i / 3);
            ASSERT_LT(face, source->indices.size() / 3);
            ASSERT_TRUE(faces.insert(face).second);
            for (unsigned j = 0; j < 3; ++j)
                EXPECT_EQ(geometry.mesh->indices.at(i + j), source->indices[face * 3 + j]);
        }
    }
    EXPECT_EQ(faces.size(), source->indices.size() / 3);
    std::vector<unsigned char> resident(groups.size(), 1);
    for (unsigned i = 0; i < groups.size(); ++i) {
        resident[i] = 0;
        if (groups[i].parent == ~0U) {
            EXPECT_THROW(assets::select_geometry_cut(geometry, w, 1, 0, resident), std::invalid_argument);
        } else {
            auto const cut = assets::select_geometry_cut(geometry, w, 1, 0, resident);
            ASSERT_TRUE(std::ranges::is_sorted(cut));
            std::set<unsigned> selected(cut.begin(), cut.end());
            EXPECT_EQ(selected.size(), cut.size());
            EXPECT_TRUE(selected.contains(groups[i].parent));
            EXPECT_FALSE(selected.contains(i));
            for (auto leaf : exact) {
                unsigned hits = 0;
                for (auto node = leaf; node != ~0U; node = groups.at(node).parent)
                    hits += selected.contains(node);
                ASSERT_EQ(hits, 1U);
            }
            // Every interior edge of the mixed-resolution grid must still
            // have two incidences. Only the original perimeter is open.
            std::map<std::pair<unsigned, unsigned>, unsigned> edges;
            for (auto node : cut) {
                auto const& group = groups[node];
                for (auto t = group.first_index; t < group.first_index + group.index_count; t += 3)
                    for (unsigned j = 0; j < 3; ++j)
                        ++edges[std::minmax(geometry.mesh->indices.at(t + j), geometry.mesh->indices.at(t + (j + 1) % 3))];
            }
            for (auto const& [edge, count] : edges) {
                auto const a = source->vertices[edge.first].position;
                auto const b = source->vertices[edge.second].position;
                bool const boundary = (a.x == b.x && std::abs(a.x) == 8.F) || (a.y == b.y && std::abs(a.y) == 8.F);
                ASSERT_EQ(count, boundary ? 1U : 2U);
            }
        }
        resident[i] = 1;
    }
}

TEST(RendererMeshLod, TurnWindowBoundsErrorAndRejectsChangedInputs) {
    auto row = test::section(1);
    row.mesh = grid();
    test::set_scale(row, {2, .5F, 1.F});
    row.bounds = test::bounds(row);
    scene::Camera          eye{.position = {2, 1, -50}};
    renderer::FrameOptions options;
    options.mesh_page_budget_kib = 1024;
    options.static_mesh_lod_error_pixels = 5;
    renderer::MeshLodWindow const window{eye, 640, 480, 5, 1024, false};
    auto                          padded = row;
    padded.bounds = renderer::turn_bounds(row.bounds, eye, window.turn_radians);
    double const bound = renderer::mesh_projected_error(padded, eye, 640, 480, 1.F, window.turn_radians);
    ASSERT_TRUE(std::isfinite(bound));
    for (float sign : {-1.F, 1.F}) {
        auto turned = eye;
        turned.turn(.1F * sign, .02F);
        ASSERT_TRUE(window.covers(turned, 640, 480, options));
        EXPECT_GE(bound, renderer::mesh_projected_error(row, turned, 640, 480, 1.F));
        turned.turn(.02F * sign, 0);
        EXPECT_FALSE(window.covers(turned, 640, 480, options));
    }
    EXPECT_FALSE(window.covers(eye, 800, 600, options));
    auto moved = eye;
    moved.move(1.F, 0, 0);
    EXPECT_FALSE(window.covers(moved, 640, 480, options));
    auto gpu = window;
    gpu.gpu_geometry = options.gpu_geometry = true;
    gpu.mapped_shadows = renderer::maps_shadows(options.technique);
    moved = eye;
    moved.position.x += .07F;
    moved.position.z += .1F;
    moved.turn(.08F, .03F);
    auto cpu_options = options;
    cpu_options.gpu_geometry = false;
    ASSERT_TRUE(window.covers(moved, 640, 480, cpu_options));
    ASSERT_TRUE(gpu.covers(moved, 640, 480, options, gpu.mapped_shadows));
    padded.bounds = renderer::turn_bounds(row.bounds, eye, gpu.turn_radians, gpu.translation_m);
    EXPECT_GE(renderer::mesh_projected_error(padded, eye, 640, 480, 1.F, gpu.turn_radians),
              renderer::mesh_projected_error(row, moved, 640, 480, 1.F));
    moved.position.y += .08F;
    EXPECT_FALSE(gpu.covers(moved, 640, 480, options, gpu.mapped_shadows));
    options.gpu_geometry = false;
    options.output = renderer::Output::PathReference;
    EXPECT_FALSE(window.covers(eye, 640, 480, options));
    options.output = renderer::Output::Lighting;
    ++options.mesh_page_budget_kib;
    EXPECT_FALSE(window.covers(eye, 640, 480, options));
}

TEST(RendererMeshLod, PreservesVertexAttributesAndProjectedBudget) {
    auto       source = grid();
    auto const levels = assets::build_static_mesh_lods(source).levels;
    require(levels.size() > 1 && levels.front().mesh == source, "Expected a reducible grid with the authored source at level zero.");
    using Bits = std::array<unsigned, 18>;
    std::set<Bits> vertices;
    for (auto const& vertex : source->vertices) {
        vertices.insert(std::bit_cast<Bits>(vertex));
    }
    for (std::size_t i = 1; i < levels.size(); ++i) {
        auto const& level = levels[i];
        auto const& mesh = *level.mesh;
        require(mesh.indices.size() < levels[i - 1].mesh->indices.size() && level.error_m >= levels[i - 1].error_m &&
                    std::isfinite(level.error_m),
                "Simplification must report ordered errors and reduce triangle counts.");
        require(mesh.texcoord_mask == 3 && mesh.tangent_texcoord == 1 && mesh.source_mesh_name == source->source_mesh_name &&
                    mesh.source_primitive_index == 7,
                "LOD lost source primitive metadata.");
        for (auto const& vertex : mesh.vertices) {
            require(vertices.contains(std::bit_cast<Bits>(vertex)), "LOD changed source tangent, colour or UV data.");
        }
    }
    auto world = test::world();
    auto row = test::section(1);
    row.mesh = source;
    row.bounds = test::bounds(row);
    world.sections.push_back(row);
    row.id = 2;
    world.sections.push_back(row);
    renderer::MeshLodCache cache;
    renderer::FrameOptions options;
    options.static_mesh_lod_error_pixels = 2;
    world.camera.far_distance_m = 1000;
    world.camera.position = {0, 0, -500};
    auto selection = cache.select(world, world.camera, 640, 480, options);
    require(selection.status.coarsened_sections == 2 && selection.status.maximum_error_pixels <= 2 &&
                selection.choices[0].mesh == selection.choices[1].mesh && selection.status.derived_bytes > 0,
            "Far instances should share a reduced level within the display pixel budget.");
    auto published = world;
    renderer::apply_mesh_lods(published, selection.choices);
    require(published.sections[1].static_mesh_lod > 0 && published.sections[1].id == 2 && world.sections[1].mesh == source,
            "Publication must preserve section identities and leave the authored snapshot alone.");
    require(cache.select(world, world.camera, 640, 480, options, selection.choices).choices == selection.choices,
            "Stable views must preserve mesh identities across frames.");
    world.camera.position = {0, 0, 0};
    require(cache.select(world, world.camera, 640, 480, options).status.coarsened_sections == 0,
            "A near-plane crossing must keep the original mesh.");
    options.output = renderer::Output::PathReference;
    options.mesh_cluster_culling = true;
    world.camera.position = {0, 0, -500};
    require(cache.select(world, world.camera, 640, 480, options).choices.empty(), "Reference must retain full authored geometry.");
}

TEST(RendererMeshLod, ClusterCoverage) {
    auto const source = grid();
    auto const clustered = assets::build_mesh_clusters(source);
    require(clustered.clusters.size() > 1 && clustered.mesh->indices.size() == source->indices.size(),
            "Indexed clusters must cover the original mesh.");
    unsigned end = 0;
    for (auto const& cluster : clustered.clusters) {
        require(cluster.first_index == end && cluster.vertex_count <= 64 && cluster.index_count <= 124 * 3 && cluster.index_count % 3 == 0,
                "Invalid cluster range.");
        end += cluster.index_count;
        for (unsigned i = cluster.first_index; i < end; ++i) {
            auto const& p = clustered.mesh->vertices.at(clustered.mesh->indices.at(i)).position;
            require(p.x >= cluster.min.x && p.x <= cluster.max.x && p.y >= cluster.min.y && p.y <= cluster.max.y && p.z >= cluster.min.z &&
                        p.z <= cluster.max.z,
                    "Cluster bounds do not contain all indexed positions.");
        }
    }
    require(end == source->indices.size(), "Cluster coverage has holes.");
}

TEST(RendererMeshLod, FoldedPagesRespectSourceEdgeFloor) {
    auto mesh = std::make_shared<assets::MeshAsset>(*grid());
    // Turn the middle column back over its neighbour. Every triangle
    // still spans at least one half-unit step along Y.
    for (auto& vertex : mesh->vertices)
        if (vertex.position.x == 0.F)
            vertex.position.x = -.75F;
    auto const hierarchy = assets::build_mesh_pages(mesh);
    unsigned   checked = 0;
    for (auto const& page : hierarchy.pages) {
        bool        positive = false, negative = false;
        auto const& group = page.bounds;
        for (auto i = group.first_index; i < group.first_index + group.index_count; i += 3) {
            auto const  point = [&](unsigned j) { return hierarchy.source->vertices[hierarchy.fine_indices[i + j]].position; };
            auto const  a = point(0), b = point(1), c = point(2);
            float const area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            positive |= area > 0;
            negative |= area < 0;
        }
        if (positive && negative && page.fallback_level()) {
            EXPECT_GE(page.error(1), .5F);
            ++checked;
        }
    }
    EXPECT_GT(checked, 0U);
}

TEST(RendererMeshLod, MixedLevelsShareEveryInteriorEdge) {
    auto const                source = grid();
    auto const                hierarchy = assets::build_mesh_pages(source);
    std::vector<std::uint8_t> levels;
    std::array<unsigned, 3>   counts{};
    for (auto const& page : hierarchy.pages) {
        for (unsigned i = 1; i <= page.fallback_level(); ++i) {
            EXPECT_LT(page.bytes(i), page.bytes(i - 1));
            EXPECT_GE(page.error(i), page.error(i - 1));
            EXPECT_TRUE(std::isfinite(page.error(i)));
        }
        auto const level = std::min(static_cast<std::uint8_t>(levels.size() % 3), page.fallback_level());
        ++counts.at(level);
        levels.push_back(level);
    }
    ASSERT_TRUE(std::ranges::all_of(counts, [](unsigned n) { return n != 0; }));
    auto const selected = assets::assemble_mesh_pages(hierarchy, levels);
    EXPECT_EQ(selected->source_primitive_index, source->source_primitive_index);
    EXPECT_EQ(selected->texcoord_mask, source->texcoord_mask);
    // On this single chart every internal directed edge must have precisely
    // one reverse edge. A crack, overlapping face or T-junction breaks this.
    std::map<std::pair<unsigned, unsigned>, unsigned> edges;
    double                                            area = 0;
    for (std::size_t i = 0; i < selected->indices.size(); i += 3) {
        auto const* face = selected->indices.data() + i;
        auto const& a = selected->vertices.at(face[0]).uv;
        auto const& b = selected->vertices.at(face[1]).uv;
        auto const& c = selected->vertices.at(face[2]).uv;
        auto const  twice_area = (b.y - a.y) * (c.x - a.x) - (b.x - a.x) * (c.y - a.y);
        ASSERT_GT(twice_area, 0.F);
        area += .5 * twice_area;
        for (unsigned j = 0; j < 3; ++j) {
            ++edges[{face[j], face[(j + 1) % 3]}];
        }
    }
    unsigned boundary = 0;
    for (auto const& [edge, n] : edges) {
        ASSERT_EQ(n, 1U);
        if (!edges.contains({edge.second, edge.first})) {
            auto const& a = selected->vertices[edge.first].uv;
            auto const& b = selected->vertices[edge.second].uv;
            EXPECT_TRUE((a.x == b.x && (a.x == 0 || a.x == 1)) || (a.y == b.y && (a.y == 0 || a.y == 1)));
            ++boundary;
        }
    }
    EXPECT_EQ(boundary, 4U * 32U);
    EXPECT_EQ(area, 1.);
    levels.front() = 3;
    EXPECT_THROW(static_cast<void>(assets::assemble_mesh_pages(hierarchy, levels)), std::out_of_range);
}

TEST(RendererMeshLod, AdjacentMaterialsKeepTheirSharedBoundary) {
    auto world = test::world();
    world.camera.position = {0, 0, -50};
    auto left = test::section(1);
    left.mesh = grid();
    left.primitive = 7;
    left.material.base_color = {1, 0, 0};
    test::set_translation(left, {-8, 0, 0});
    left.bounds = test::bounds(left);
    auto right = test::section(1);
    auto mesh = std::make_shared<assets::MeshAsset>(*left.mesh);
    mesh->source_primitive_index = 8;
    right.mesh = mesh;
    right.primitive = 8;
    right.material.base_color = {0, 1, 0};
    test::set_translation(right, {8, 0, 0});
    right.bounds = test::bounds(right);
    world.sections = {left, right};

    renderer::MeshLodCache cache;
    renderer::FrameOptions options;
    options.static_mesh_lod_error_pixels = .000001F;
    for (unsigned budget : {1U, 14U, 1024U}) {
        options.mesh_page_budget_kib = budget;
        auto const  selection = cache.select(world, world.camera, 640, 480, options);
        auto const& pages = selection.status.paging;
        ASSERT_GT(pages.pages, 1U);
        EXPECT_LE(pages.admitted, pages.requested);
        EXPECT_EQ(pages.admitted, pages.resident); // CPU fixture has no device publication failure.
        if (budget == 1) {
            ASSERT_EQ(pages.resident, 0U);
        } else if (budget == 14) {
            ASSERT_GT(pages.resident, 0U);
            ASSERT_LT(pages.resident, pages.pages);
        } else {
            ASSERT_EQ(pages.resident, pages.pages);
        }
        auto published = world;
        renderer::apply_mesh_lods(published, selection.choices);
        ASSERT_EQ(published.sections.size(), 2U);
        ASSERT_EQ(published.sections[0].primitive, 7U);
        ASSERT_EQ(published.sections[1].primitive, 8U);
        for (auto const& row : published.sections) {
            bool const red = row.primitive == 7;
            EXPECT_EQ(row.id, 1U);
            EXPECT_EQ(row.mesh->source_primitive_index, row.primitive);
            EXPECT_EQ(row.material.base_color.x, red ? 1.F : 0.F);
            EXPECT_EQ(row.material.base_color.y, red ? 0.F : 1.F);
            // Both charts must use every authored half-metre segment, with
            // opposite winding and discontinuous U at the same world edge.
            std::set<float> segments;
            auto const&     indices = row.mesh->indices;
            for (std::size_t i = 0; i < indices.size(); i += 3) {
                for (unsigned j = 0; j < 3; ++j) {
                    auto const& a = row.mesh->vertices.at(indices.at(i + j));
                    auto const& b = row.mesh->vertices.at(indices.at(i + (j + 1) % 3));
                    if (a.position.x + row.transform._41 != 0 || b.position.x + row.transform._41 != 0) {
                        continue;
                    }
                    EXPECT_EQ(a.position.z, 0.F);
                    EXPECT_EQ(b.position.z, 0.F);
                    EXPECT_EQ(a.uv.x, red ? 1.F : 0.F);
                    EXPECT_EQ(b.uv.x, a.uv.x);
                    EXPECT_EQ(b.position.y - a.position.y, red ? -.5F : .5F);
                    EXPECT_TRUE(segments.insert(std::min(a.position.y, b.position.y)).second);
                }
            }
            EXPECT_EQ(segments.size(), 32U);
            for (unsigned i = 0; i < 32; ++i) {
                EXPECT_TRUE(segments.contains(.5F * float(i) - 8.F));
            }
        }
    }
}

TEST(RendererMeshLod, ProjectedPageRouteAndSharedScaleHysteresis) {
    auto world = test::world();
    auto row = test::section(1);
    row.mesh = grid();
    row.primitive = 7;
    row.material.base_color = {1, 0, 0};
    row.bounds = test::bounds(row);
    world.sections.push_back(row);
    row.id = 2;
    row.primitive = 8;
    row.material.base_color = {0, 1, 0};
    test::set_scale(row, {2, 2, 2});
    row.bounds = test::bounds(row);
    world.sections.push_back(row);
    renderer::MeshLodCache cache;
    renderer::FrameOptions options;
    options.mesh_page_budget_kib = 1;
    options.static_mesh_lod_error_pixels = .00001F;
    world.camera.position = {0, 0, -50};
    auto const select = [&] {
        auto        next = cache.select(world, world.camera, 640, 480, options);
        auto const& stats = next.status.paging;
        std::cout << "Page route z=" << world.camera.position.z << " target_px=" << stats.target_error_pixels
                  << " achieved_px=" << next.status.maximum_error_pixels << " retained=" << stats.retained
                  << " levels=" << stats.level_counts[0] << '/' << stats.level_counts[1] << '/' << stats.level_counts[2] << '\n';
        EXPECT_EQ(next.choices[0].mesh, next.choices[1].mesh);
        EXPECT_EQ(stats.requested, stats.resident + stats.over_budget);
        EXPECT_EQ(stats.pages, stats.level_counts[0] + stats.level_counts[1] + stats.level_counts[2]);
        return next;
    };
    auto const coarse = select();
    ASSERT_EQ(coarse.status.paging.resident, 0U);
    EXPECT_EQ(coarse.status.paging.unmet_pages, coarse.status.paging.requested);
    ASSERT_GT(coarse.status.paging.level_counts[2], 0U);
    ASSERT_GT(coarse.status.maximum_error_pixels, 0.);
    auto published = world;
    renderer::apply_mesh_lods(published, coarse.choices);
    EXPECT_EQ(published.sections[0].primitive, 7U);
    EXPECT_EQ(published.sections[1].primitive, 8U);
    EXPECT_EQ(published.sections[0].material.base_color.x, 1.F);
    EXPECT_EQ(published.sections[1].material.base_color.y, 1.F);
    auto smaller = world;
    smaller.sections.pop_back();
    renderer::MeshLodCache other;
    EXPECT_LT(other.select(smaller, world.camera, 640, 480, options).status.maximum_error_pixels, coarse.status.maximum_error_pixels);
    options.mesh_page_budget_kib = 1024;
    auto const full = select();
    ASSERT_EQ(full.status.paging.over_budget, 0U);
    EXPECT_EQ(full.status.paging.unmet_pages, 0U);
    EXPECT_LE(full.status.maximum_error_pixels, options.static_mesh_lod_error_pixels);
    options.static_mesh_lod_error_pixels = static_cast<float>(coarse.status.maximum_error_pixels / .9);
    // At -50 the worst fallback is within budget but lacks the 15% headroom
    // to release detail. Approach and retreat through that same view.
    world.camera.position.z = -150;
    ASSERT_EQ(select().status.paging.resident, 0U);
    world.camera.position.z = -50;
    auto const approaching = select();
    ASSERT_EQ(approaching.status.paging.resident, 0U);
    ASSERT_LE(approaching.status.maximum_error_pixels, options.static_mesh_lod_error_pixels);
    world.camera.position.z = -40;
    auto const refined = select();
    ASSERT_GT(refined.status.paging.loads, 0U);
    ASSERT_LE(refined.status.maximum_error_pixels, options.static_mesh_lod_error_pixels);
    {
        // Fund one intermediate page. A large turn expands its bounds
        // across the near plane and asks for exact vertices, but the
        // intermediate cut still satisfies the actual camera.
        auto limited = options;
        limited.mesh_page_budget_kib = 10;
        renderer::MeshLodCache pressure;
        auto const             visible = pressure.select(world, world.camera, 640, 480, limited);
        auto const             turn = pressure.select(world, world.camera, 640, 480, limited, {}, 1.F);
        ASSERT_EQ(visible.status.paging.level_counts[1], 1U);
        ASSERT_EQ(visible.status.paging.degraded, 0U);
        ASSERT_EQ(turn.status.paging.degraded, 1U);
        ASSERT_EQ(turn.choices, visible.choices);
        EXPECT_EQ(visible.status.paging.unmet_pages, visible.status.paging.requested - 1U);
        EXPECT_EQ(turn.status.paging.unmet_pages, visible.status.paging.unmet_pages);
    }
    world.camera.position.z = -50;
    auto const held = select();
    EXPECT_GT(held.status.paging.retained, 0U);
    EXPECT_GT(held.status.paging.resident, 0U);
    auto const stable = select();
    EXPECT_EQ(stable.status.paging.loads, 0U);
    EXPECT_EQ(stable.choices, held.choices);
    world.camera.position.z = -150;
    EXPECT_EQ(select().status.paging.resident, 0U);
    world.camera.near_distance_m = 2;
    // At the center of the scaled grid the front half of each central
    // page straddles z = 2 while the back half remains in view.
    world.camera.position.z = -1.6F;
    auto const crossing = select();
    EXPECT_GT(crossing.status.paging.level_counts[0], 0U);
    EXPECT_TRUE(std::isfinite(crossing.status.maximum_error_pixels));
    options.mesh_page_budget_kib = 10;
    auto const partial = select();
    EXPECT_GT(partial.status.paging.degraded, 0U);
    EXPECT_GT(partial.status.paging.level_counts[1], 0U);
    EXPECT_LE(partial.status.paging.resident_bytes, 10U * 1024U);
    EXPECT_EQ(select().status.paging.loads, 0U);
    options.mesh_page_budget_kib = 1;
    auto const denied = select();
    EXPECT_GT(denied.status.paging.over_budget, 0U);
    EXPECT_TRUE(std::isinf(denied.status.maximum_error_pixels));
    EXPECT_FALSE(denied.choices[0].mesh->indices.empty());
}

TEST(RendererMeshLod, BoundedSharedDetailPages) {
    auto world = test::world();
    auto row = test::section(1);
    auto mesh = std::make_shared<assets::MeshAsset>(*grid());
    for (auto& vertex : mesh->vertices) {
        vertex.position.z = .125F * (1 + std::sin(vertex.position.x * 2) * std::cos(vertex.position.y * 2));
    }
    row.mesh = mesh;
    row.bounds = test::bounds(row);
    world.sections = {row, row};
    world.sections.back().id = 2;
    world.camera.position = {0, 0, -25};
    renderer::MeshLodCache cache;
    renderer::FrameOptions options;
    options.static_mesh_lod_error_pixels = .001F;
    options.mesh_page_budget_kib = 32;
    auto        selection = cache.select(world, world.camera, 640, 480, options);
    auto const& pages = selection.status.paging;
    require(pages.pages > 1 && pages.requested > 1 && pages.resident > 0 && pages.resident_bytes <= 32 * 1024 && pages.over_budget > 0 &&
                pages.requested == pages.resident + pages.over_budget && pages.loads == pages.resident,
            "A small budget must select fine pages while keeping fallback geometry for denied requests.");
    require(selection.status.coarsened_sections == 2 && selection.choices[0].mesh == selection.choices[1].mesh &&
                selection.choices[0].mesh->indices.size() < mesh->indices.size(),
            "Instances must share one selected representation and report coarse geometry.");
    auto stable = cache.select(world, world.camera, 640, 480, options, selection.choices);
    require(stable.choices == selection.choices && stable.status.paging.loads == 0,
            "Identical views must not reload or republish stable pages.");
    options.mesh_page_budget_kib = 1024;
    auto full = cache.select(world, world.camera, 640, 480, options, stable.choices);
    require(full.status.paging.over_budget == 0 && full.status.paging.resident > pages.resident &&
                full.choices.front().mesh->indices.size() > selection.choices.front().mesh->indices.size(),
            "Increasing the page budget must resolve visible requests.");
    world.camera.position = {0, 0, 25};
    auto hidden = cache.select(world, world.camera, 640, 480, options, full.choices);
    require(hidden.status.paging.resident == 0 && hidden.choices.front().mesh && !hidden.choices.front().mesh->indices.empty(),
            "Off-screen geometry must retain its coarse fallback for shadows and rays.");
    options.output = renderer::Output::PathReference;
    require(cache.select(world, world.camera, 640, 480, options).choices.empty(), "Reference bypasses the residency budget.");
}

TEST(RendererMeshLodGpu, RepeatedSourceSelectsNearAndFarCutsWithoutRepublication) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    MeshLodCache     cache(resources.get());
    auto             world = test::world();
    world.camera.position = {};
    auto mesh = std::make_shared<assets::MeshAsset>(*grid());
    auto split = mesh->vertices.at(mesh->indices[3]);
    split.uv.x += .25F;
    split.color.w = 0.F;
    mesh->indices[3] = static_cast<unsigned>(mesh->vertices.size());
    mesh->vertices.push_back(split);
    auto row = test::section(1);
    row.mesh = mesh;
    for (unsigned i = 0; i < 4097; ++i) {
        row.id = i + 1;
        test::set_translation(row, {100000, 0, 20});
        row.bounds = test::bounds(row);
        world.sections.push_back(row);
    }
    FrameOptions frame;
    frame.mesh_page_budget_kib = 1024;
    frame.static_mesh_lod_error_pixels = 1.F;
    frame.gpu_geometry = frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    frame.capture_occlusion_counts = true;
    frame.technique = Technique::Off;
    frame.ambient_occlusion = false;
    auto selection = cache.select(world, world.camera, 640, 480, frame);
    {
        auto shared = cache.select(world, world.camera, 640, 480, frame, {}, 0.F, false, {.shadow_maps = true});
        auto view = world;
        renderer::apply_mesh_lods(view, shared.choices);
        ASSERT_EQ(view.sections.size(), world.sections.size() * 2);
        EXPECT_EQ(view.sections.front().mesh, row.mesh);
        EXPECT_TRUE(view.sections.front().map_caster());
        EXPECT_FALSE(view.sections[1].map_caster());
    }
    {
        graphics::ResidencyPressure pressure;
        pressure.lower_priority.set(static_cast<size_t>(graphics::MemorySubsystem::MeshPages));
        auto denied =
            cache.select(world, world.camera, 640, 480, frame, {}, 0.F, true, {.rays = true, .shadow_maps = true, .pressure = pressure});
        EXPECT_EQ(denied.status.replacement_bytes, 0U);
        EXPECT_EQ(denied.status.paging.fallback, MeshPageFallback::ResidencyPriority);
        auto view = world;
        apply_mesh_lods(view, denied.choices);
        ASSERT_EQ(view.sections.size(), world.sections.size());
        EXPECT_EQ(view.sections.front().mesh, row.mesh);
        EXPECT_EQ(view.sections.front().readers, (scene::GeometryReaders{true, true, true}));
    }
    ASSERT_TRUE(selection.status.resident_instances);
    ASSERT_GT(selection.status.replacement_bytes, 0U);
    EXPECT_LE(selection.status.replacement_bytes, 1024U * frame.mesh_page_budget_kib);
    auto const& draws = selection.choices.front().clusters;
    ASSERT_TRUE(draws);
    ASSERT_EQ(draws, selection.choices.back().clusters);
    ASSERT_TRUE(draws->position_indices);
    ASSERT_EQ(draws->position_indices->size(), draws->mesh->indices.size());
    EXPECT_NE(*draws->position_indices, draws->mesh->indices);
    EXPECT_EQ(selection.status.coverage_index_bytes, draws->position_indices->size() * sizeof(unsigned));
    EXPECT_LE(selection.status.coverage_index_bytes + selection.status.replacement_bytes, 1024U * frame.mesh_page_budget_kib);
    for (size_t corner = 0; corner < draws->mesh->indices.size(); ++corner) {
        auto const& vertices = draws->mesh->vertices;
        auto const& exact = vertices.at(draws->mesh->indices[corner]).position;
        auto const& coverage = vertices.at(draws->position_indices->at(corner)).position;
        EXPECT_EQ((std::bit_cast<std::array<unsigned, 3>>(exact)), (std::bit_cast<std::array<unsigned, 3>>(coverage)));
    }
    auto constrained = frame;
    constrained.mesh_page_budget_kib = static_cast<unsigned>((selection.status.replacement_bytes + 1023) / 1024);
    auto const limited = cache.select(world, world.camera, 640, 480, constrained);
    ASSERT_TRUE(limited.choices.front().clusters);
    EXPECT_EQ(limited.status.replacement_bytes, selection.status.replacement_bytes);
    EXPECT_EQ(limited.status.coverage_index_bytes, 0U);
    EXPECT_FALSE(limited.choices.front().clusters->position_indices);
    EXPECT_TRUE(draws->position_indices);
    auto const restored = cache.select(world, world.camera, 640, 480, frame);
    EXPECT_EQ(restored.status.coverage_index_bytes, selection.status.coverage_index_bytes);
    EXPECT_NE(restored.choices.front().mesh, limited.choices.front().mesh);
    ASSERT_EQ(draws->clusters.size(), 2U);
    auto const threshold = draws->clusters.back().refine_below_w;
    ASSERT_GT(threshold, 1.F);
    world.camera.far_distance_m = threshold * 5.F;
    for (unsigned i : {0U, 1U}) {
        auto& visible = world.sections[i];
        test::set_translation(visible, {0, 0, (i ? 2.F : .5F) * threshold});
        visible.bounds = test::bounds(visible);
    }
    Renderer viewer(device, test::shader_assets(), resources);
    viewer.resize(640, 480);
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_culling_counts(), (std::vector<unsigned>{1U, 1U}));
    // Inject a denied device allocation from a competing reader without
    // changing the camera. Alter only the competing subsystem's priority.
    using graphics::MemorySubsystem;
    auto const saved = device.gpu_memory_snapshot().residency.policy;
    for (auto group : {MemorySubsystem::Shadows, MemorySubsystem::RayTracing}) {
        auto policy = saved;
        policy.budgets[static_cast<std::size_t>(MemorySubsystem::MeshPages)].priority = 2;
        policy.budgets[static_cast<std::size_t>(group)].priority = 3;
        device.set_residency_policy(policy);
        graphics::ResidencyDemand denied;
        denied.request(group, graphics::ResidencyShortfall::Device);
        graphics::publish_residency_demand(device.native(), UINT64_MAX, denied);
        viewer.prepare(world.camera, frame);
        EXPECT_EQ(viewer.mesh_lods().replacement_bytes, 0U);
        EXPECT_EQ(viewer.mesh_lods().paging.fallback, MeshPageFallback::ResidencyPriority);
        policy.budgets[static_cast<std::size_t>(group)].priority = 1;
        device.set_residency_policy(policy);
        viewer.prepare(world.camera, frame);
        EXPECT_GT(viewer.mesh_lods().replacement_bytes, 0U);
        graphics::publish_residency_demand(device.native(), UINT64_MAX, {});
        // Submit the replacement before measuring the next camera-only turn.
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.capture_culling_counts(), (std::vector<unsigned>{1U, 1U}));
    }
    device.set_residency_policy(saved);
    world.camera.position.z -= threshold;
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_culling_counts(), (std::vector<unsigned>{0U, 2U}));
    EXPECT_EQ(viewer.mesh_lods().paging.visibility.header_bytes, 0U);
    world.camera.near_distance_m = 3.F * threshold + .1F;
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_culling_counts(), (std::vector<unsigned>{1U, 0U}));
    device.wait_idle();
}

TEST(RendererMeshLodGpu, RepeatedCutoutsKeepSourceHitsAcrossPagingAndMipBudgets) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets()), control(device, test::shader_assets());
    viewer.resize(512, 256);
    control.resize(512, 256);
    auto world = test::world();
    world.camera.position = {0, 0, -12};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 32.F;
    world.camera.orthographic_height_m = 16.F;
    world.bounds = {{-16, -8, 0}, {16, 8, .25F}};
    auto                                  mesh = grid(64);
    constexpr std::array<std::uint8_t, 4> alpha{0, 64, 192, 255};
    std::vector<std::uint8_t>             pixels(512 * 512 * 4, 255);
    for (unsigned i = 0; i < 512 * 512; ++i)
        pixels[4 * i + 3] = alpha[(i % 512) / 128];
    auto image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({512, 512, std::move(pixels)})});
    for (unsigned id : {1U, 2U}) {
        auto& row = world.sections.emplace_back(test::section(id));
        row.mesh = mesh;
        row.foliage_owner = 33;
        test::set_translation(row, {id == 1 ? -8.F : 8.F, 0, 0});
        row.bounds = test::bounds(row);
        row.material.double_sided = true;
        row.material.unlit = true;
        row.material.base_color_texture.image = image;
    }
    auto frame = geometry_fixture_options(Output::BaseColor);
    frame.output = Output::Lighting;
    frame.capture_guides = true;
    auto paged = frame;
    paged.gpu_geometry = paged.mesh_cluster_culling = paged.gpu_frustum_culling = true;
    paged.static_mesh_lod_error_pixels = 64.F;
    paged.material_mip_upload_kib = 1;
    for (float cutoff : {.125F, .5F, .875F}) {
        SCOPED_TRACE(cutoff);
        for (auto& row : world.sections)
            row.material.alpha_cutoff = cutoff;
        test::publish(control, world, false);
        control.draw(world.camera, frame);
        auto const expected = control.capture_source_hits();
        auto const depth = control.capture_visibility().depth;
        for (unsigned budget : {1U, 32768U}) {
            SCOPED_TRACE(budget);
            paged.mesh_page_budget_kib = budget;
            viewer.set_interactive_world(world, paged);
            viewer.draw(world.camera, paged);
            auto const inventory = viewer.frame_plan().geometry_sources;
            ASSERT_TRUE(inventory);
            ASSERT_EQ(inventory->sources.size(), 1U);
            auto const& source = inventory->sources.front();
            EXPECT_EQ(source.count, 2U);
            EXPECT_EQ(source.contract.producer, "foliage");
            EXPECT_EQ(source.contract.surface, "masked");
            EXPECT_FALSE(source.contract.camera_detail);
            auto const hits = viewer.capture_source_hits();
            EXPECT_EQ(hits, expected);
            EXPECT_EQ(viewer.capture_visibility().depth, depth);
            EXPECT_EQ(viewer.material_mips().streamed, 0U);
            auto const trace = viewer.capture_geometry_trace();
            ASSERT_EQ(trace.rows.size(), 2U);
            EXPECT_EQ(trace.rows[0].vertex_allocation, trace.rows[1].vertex_allocation);
            EXPECT_EQ(trace.rows[0].index_allocation, trace.rows[1].index_allocation);
            // Check each stripe against the authored texture, independently of the control renderer.
            for (unsigned side : {0U, 1U}) {
                for (unsigned band = 0; band < alpha.size(); ++band) {
                    auto const& hit = hits.at(128 * 512 + side * 256 + band * 64 + 32);
                    bool const  covered = alpha[band] >= 255.F * cutoff;
                    EXPECT_EQ(hit.entity, covered ? side + 1 : 0U);
                    if (covered) {
                        EXPECT_EQ(hit.foliage_owner, 33U);
                        EXPECT_LT(hit.triangle, mesh->indices.size() / 3);
                    }
                }
            }
        }
    }
}

TEST(RendererMeshLodGpu, PositionCoveragePreservesOriginalShadingAndMaskedSeams) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         viewer(device, test::shader_assets(), resources), control(device, test::shader_assets());
    viewer.resize(320, 240);
    control.resize(320, 240);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto mesh = std::make_shared<assets::MeshAsset>(*grid(1));
    // The second triangle has zero vertex alpha and different color.
    for (unsigned i = 3; i < 6; ++i) {
        auto v = mesh->vertices.at(mesh->indices[i]);
        v.color = {1, 0, 0, 0};
        mesh->indices[i] = static_cast<unsigned>(mesh->vertices.size());
        mesh->vertices.push_back(v);
    }
    auto clusters = std::make_shared<assets::ClusteredMesh>();
    clusters->mesh = mesh;
    auto const original = grid(1);
    clusters->position_indices = std::make_shared<std::vector<unsigned> const>(original->indices.begin(), original->indices.end());
    auto& row = world.sections.emplace_back(test::section(1));
    row.mesh = mesh;
    row.material.double_sided = true;
    FrameOptions frame;
    frame.technique = Technique::Hard;
    frame.ambient_occlusion = false;
    for (float cutoff : {0.F, .75F, 0.F}) {
        row.material.alpha_cutoff = cutoff;
        row.mesh_clusters.reset();
        test::publish(control, world, false);
        row.mesh_clusters = clusters;
        test::publish(viewer, world, false);
        ASSERT_GT(resources->find_mesh(*mesh)->coverage_view.SizeInBytes, 0U);
        control.draw(world.camera, frame);
        viewer.draw(world.camera, frame);
        auto const ids = viewer.capture_surface_ids().pixels;
        EXPECT_EQ(ids, control.capture_surface_ids().pixels);
        EXPECT_GT(std::ranges::count(ids, 1U), 0);
        if (cutoff > 0)
            EXPECT_GT(std::ranges::count(ids, 0U), 0);
        EXPECT_EQ(viewer.capture_linear().pixels, control.capture_linear().pixels);
    }
}

TEST(RendererMeshLod, DirectionalErrorUsesActualTexelFootprint) {
    DirectX::XMFLOAT4X4 matrix{};
    DirectX::XMStoreFloat4x4(&matrix, DirectX::XMMatrixOrthographicLH(64.F, 32.F, .1F, 200.F));
    for (float error : {.5F, 1.F, 2.F}) {
        auto const view = renderer::shadow_volume(matrix, 1024, error);
        EXPECT_FLOAT_EQ(view.shadow_tolerance.w, error * 32.F / 1024.F);
    }
    EXPECT_EQ(renderer::shadow_volume(matrix, 0).shadow_tolerance.w, 0.F);
    DirectX::XMStoreFloat4x4(&matrix, DirectX::XMMatrixPerspectiveFovLH(1.F, 1.F, .1F, 200.F));
    auto const cone = renderer::shadow_volume(matrix, 1024);
    EXPECT_FLOAT_EQ(cone.shadow_tolerance.w, 0.F);
    EXPECT_NEAR(cone.shadow_tolerance.z, 1.F / (1024.F * std::hypot(matrix._11, 1.F, 1.F)), 1e-8F);
}

TEST(RendererMeshLodGpu, CameraAndDirectionalShadowSelectIndependentRanges) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    for (bool wave : {false, true}) {
        Renderer viewer(device, test::shader_assets(), resources);
        viewer.resize(320, 240);
        auto world = test::world();
        world.camera.position = {0, 0, -6};
        world.lights.front().properties.shadows = true;
        auto&          row = world.sections.emplace_back(test::section(1));
        auto           mesh = std::make_shared<assets::MeshAsset>(*row.mesh);
        unsigned const count = static_cast<unsigned>(mesh->indices.size());
        mesh->indices.insert(mesh->indices.end(), row.mesh->indices.begin(), row.mesh->indices.end());
        auto draws = std::make_shared<assets::ClusteredMesh>();
        draws->mesh = mesh;
        draws->clusters = {{mesh->min, mesh->max, 0, count, 0, 1}, {mesh->min, mesh->max, count, count}};
        // Identical triangles isolate selection and let the test compare
        // coverage while independently controlling both error domains.
        draws->clusters.back().refine_below_w = 10.F;
        draws->clusters.back().shadow_error_m = .00001F;
        row.mesh = mesh;
        row.mesh_clusters = draws;
        FrameOptions frame;
        frame.technique = Technique::Hard;
        frame.ambient_occlusion = false;
        frame.gpu_frustum_culling = frame.gpu_shadow_culling = true;
        frame.wave_culling = wave;
        test::publish(viewer, world, false);
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.capture_culling_counts(), (std::vector<unsigned>{1, 0}));
        auto const shadows = viewer.capture_shadow_culling_counts();
        ASSERT_FALSE(shadows.empty());
        EXPECT_EQ(shadows.front(), (std::vector<unsigned>{0, 1}));
        world.camera.position.z = -20.F;
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.capture_culling_counts(), (std::vector<unsigned>{0, 1}));
        EXPECT_LT(viewer.frame_plan().dirty_shadow_views, shadows.size());

        world.lights.clear();
        auto& light = world.lights.emplace_back();
        light.entity = 40;
        light.kind = scene::LightKind::Point;
        light.position = {0, 0, -6};
        light.properties.intensity = 350;
        light.properties.shadows = true;
        light.properties.range = 0;
        frame.paged_local_shadows = true;
        test::publish(viewer, world, false);
        viewer.draw(world.camera, frame);
        auto const faces = viewer.capture_shadow_culling_counts();
        ASSERT_GE(faces.size(), 6U);
        EXPECT_EQ(std::ranges::count(std::span(faces).last(6), std::vector<unsigned>{0, 1}), 1);
        world.camera.position.z = -6.F;
        viewer.draw(world.camera, frame);
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::LocalShadows));
        light.kind = scene::LightKind::Spot;
        light.properties.direction = {0, 0, 1};
        light.properties.range = 18;
        light.properties.inner_degrees = 22;
        light.properties.outer_degrees = 36;
        test::publish(viewer, world, false);
        viewer.draw(world.camera, frame);
        auto const spot = viewer.capture_shadow_culling_counts();
        ASSERT_FALSE(spot.empty());
        EXPECT_EQ(spot.back(), (std::vector<unsigned>{0, 1}));
        // A scissored refresh must preserve the existing slice's cut.
        // Switching to exact direct fallback (and back) replaces it all.
        for (auto [x, indirect] : {std::pair{.01F, true}, std::pair{.02F, false}, std::pair{.03F, true}}) {
            test::set_translation(row, {x, 0, 0});
            frame.gpu_shadow_culling = indirect;
            test::publish(viewer, world, false);
            viewer.draw(world.camera, frame);
            auto const pages = viewer.local_shadow_pages().updated_pages;
            EXPECT_GT(pages, 0U);
            if (x == .01F) {
                EXPECT_LT(pages, LocalShadowMaps::pages_per_slice);
                auto const partial = viewer.capture_shadow_culling_counts();
                ASSERT_FALSE(partial.empty());
                EXPECT_EQ(partial.back(), (std::vector<unsigned>{0, 1}));
            } else {
                EXPECT_EQ(pages, LocalShadowMaps::pages_per_slice);
            }
        }
        light.position.z = -.1F;
        test::publish(viewer, world, false);
        viewer.draw(world.camera, frame);
        auto const close_spot = viewer.capture_shadow_culling_counts();
        ASSERT_FALSE(close_spot.empty());
        EXPECT_EQ(close_spot.back(), (std::vector<unsigned>{1, 0}));

        // Cover both mask words, a partial group, a hole, and a switch
        // inside a run. Every visible instance must keep its original ID.
        auto prototype = world.sections.front();
        world.sections.clear();
        world.camera.position.z = -6.F;
        for (unsigned i = 0; i < 131; ++i) {
            auto& copy = world.sections.emplace_back(prototype);
            copy.id = i + 1;
            test::set_translation(copy, {i == 32 ? 10000.F : 0.F, 0.F, (i >= 44 && i < 127) ? 12.F : 0.F});
        }
        test::publish(viewer, world, false);
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.capture_culling_counts(), (std::vector<unsigned>{47, 83}));
        auto const ids = viewer.capture_surface_ids().pixels;
        frame.gpu_frustum_culling = false;
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.capture_surface_ids().pixels, ids);
    }
}

TEST(RendererMeshLod, SubPageSourcesStayExactAcrossPrimaryMethods) {
    using namespace renderer;
    auto world = test::world();
    auto row = test::section(1);
    row.mesh = grid(16);
    row.bounds = test::bounds(row);
    world.sections = {row};
    world.camera.position = {0, 0, -400};
    FrameOptions frame;
    frame.static_mesh_lod_error_pixels = 25.F;
    MeshLodCache cache;
    auto const   standalone = cache.select(world, world.camera, 854, 480, frame);
    ASSERT_GT(standalone.status.coarsened_sections, 0U);
    frame.mesh_page_budget_kib = 1024;
    for (bool rays : {false, true}) {
        frame.primary_visibility = rays ? scene::PrimaryVisibility::SoftwareRay : scene::PrimaryVisibility::Raster;
        auto const selection = cache.select(world, world.camera, 854, 480, frame, {}, 0.F, false, {.rays = rays});
        ASSERT_EQ(selection.choices.size(), 1U);
        EXPECT_EQ(selection.choices.front().mesh, row.mesh);
        EXPECT_EQ(selection.status.coarsened_sections, 0U);
        EXPECT_EQ(selection.status.paging.routing.small_meshes, 1U);
    }
}

TEST(RendererMeshLodGpu, SmallSourcesStayExactAcrossGpuPageChanges) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = test::world();
    auto&            row = world.sections.emplace_back(test::section(1));
    row.mesh = grid(16);
    row.bounds = test::bounds(row);
    auto blend = row;
    blend.material.alpha_blend = true;
    blend.id = 2;
    auto animated = row;
    auto mesh = std::make_shared<assets::MeshAsset>(*row.mesh);
    mesh->deformation_active = true;
    animated.mesh = mesh;
    animated.id = 3;
    world.sections.push_back(blend);
    world.sections.push_back(animated);
    FrameOptions frame;
    frame.mesh_page_budget_kib = 1024;
    frame.static_mesh_lod_error_pixels = 5.F;
    frame.gpu_geometry = frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    for (float distance : {1.F, 400.F}) {
        world.camera.position.z = -distance;
        auto const  selection = cache.select(world, world.camera, 640, 480, frame);
        auto const& routing = selection.status.paging.routing;
        EXPECT_EQ(routing.total(), world.sections.size());
        EXPECT_EQ(routing.small_meshes, 1U);
        EXPECT_EQ(routing.dynamic, 1U);
        EXPECT_EQ(routing.material, 1U);
        EXPECT_EQ(selection.choices.front().mesh, blend.mesh);
        EXPECT_FALSE(selection.choices.front().clusters);
        EXPECT_EQ(selection.status.rendered_triangles, blend.mesh->indices.size() / 3);
        EXPECT_EQ(selection.status.derived_bytes, 0U);
    }
}

TEST(RendererMeshLodGpu, DisconnectedTrianglesKeepExactSourceAcrossDistances) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = test::world();
    auto             mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {0, 0, 0};
    mesh->max = {32, 32, 0};
    for (unsigned i = 0; i < 1024; ++i) {
        float const x = float(i % 32), y = float(i / 32);
        for (auto point : {DirectX::XMFLOAT3{x, y, 0}, DirectX::XMFLOAT3{x, y + .5F, 0}, DirectX::XMFLOAT3{x + .5F, y, 0}}) {
            assets::MeshVertex vertex{};
            vertex.position = point;
            mesh->indices.push_back(static_cast<unsigned>(mesh->vertices.size()));
            mesh->vertices.push_back(vertex);
        }
    }
    auto& row = world.sections.emplace_back(test::section(1));
    row.mesh = mesh;
    row.bounds = test::bounds(row);
    FrameOptions frame;
    frame.mesh_page_budget_kib = 1024;
    frame.static_mesh_lod_error_pixels = 1.F;
    frame.gpu_geometry = frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    for (float distance : {1.F, 400.F}) {
        world.camera.position.z = -distance;
        auto const selection = cache.select(world, world.camera, 640, 480, frame);
        EXPECT_EQ(selection.choices.front().mesh, mesh);
        EXPECT_FALSE(selection.choices.front().pages);
        EXPECT_TRUE(selection.uploads.empty());
        EXPECT_EQ(selection.status.rendered_triangles, 1024U);
    }
}

TEST(RendererMeshLodGpu, DistinctSourcesShareOnePageSubmission) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = test::world();
    world.camera.position = {0, 0, -25};
    for (unsigned id : {1U, 2U}) {
        auto& row = world.sections.emplace_back(test::section(id));
        row.mesh = grid(31U + id);
        row.bounds = test::bounds(row);
    }
    FrameOptions frame;
    frame.mesh_page_budget_kib = 1024;
    frame.static_mesh_lod_error_pixels = .001F;
    auto const before = device.last_submission();
    auto const selection = cache.select(world, world.camera, 640, 480, frame);
    ASSERT_EQ(device.last_submission(), before + 1U);
    ASSERT_FALSE(selection.uploads.empty());
    EXPECT_NE(selection.uploads.front().source, selection.uploads.back().source);
    std::size_t offset = 0;
    for (auto const& range : selection.uploads) {
        EXPECT_EQ(range.staging_offset, offset);
        offset += range.bytes;
    }
    EXPECT_EQ(offset, selection.status.paging.staging_bytes);
    auto const stable = cache.select(world, world.camera, 640, 480, frame);
    EXPECT_TRUE(stable.uploads.empty());
    EXPECT_EQ(device.last_submission(), before + 1U);
    device.wait_idle();
}

TEST(RendererMeshLodGpu, OnlyCameraPlacementsCompeteForSharedPages) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = test::world();
    world.camera.position = {0, 0, -25};
    auto row = test::section(1);
    row.mesh = grid(128);
    row.bounds = test::bounds(row);
    world.sections.push_back(row);
    FrameOptions frame;
    frame.gpu_geometry = frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    frame.mesh_page_budget_kib = 1;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.recover_mesh_detail = false;
    auto const control = cache.select(world, world.camera, 640, 480, frame);
    ASSERT_TRUE(control.choices.front().pages);
    ASSERT_GT(control.status.paging.page_rows, 1U);

    row.id = 2;
    row.readers.camera = false;
    world.sections.push_back(row);
    graphics::ResidencyPressure pressure;
    pressure.lower_priority.set();
    auto const  selected = cache.select(world, world.camera, 640, 480, frame, {}, MeshLodWindow::turn_radians, true,
                                        {.rays = true, .shadow_maps = true, .pressure = pressure});
    auto const& paging = selected.status.paging;
    ASSERT_EQ(paging.page_rows, control.status.paging.page_rows);
    EXPECT_EQ(paging.routing.fixed_only, 1U);
    EXPECT_FALSE(selected.choices.back().pages);
    ASSERT_TRUE(selected.feedback);
    EXPECT_EQ(selected.feedback->candidates.size(), selected.feedback->ranges.size());
    EXPECT_GT(selected.feedback->ranges.size(), 0U);

    apply_mesh_lods(world, selected.choices);
    ASSERT_EQ(world.sections.size(), paging.page_rows + 2U);
    for (auto const& published : world.sections) {
        if (published.mesh_page) {
            EXPECT_EQ(published.id, 1U);
            EXPECT_EQ(published.readers, (scene::GeometryReaders{true, false, false}));
        } else {
            EXPECT_EQ(published.mesh, row.mesh);
            EXPECT_EQ(published.readers, (scene::GeometryReaders{false, true, true}));
        }
    }
}

TEST(RendererMeshLodGpu, SharedPageRangesAndAdmission) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = test::world();
    world.camera.position = {0, 0, -25};
    auto row = test::section(1);
    row.mesh = grid();
    row.bounds = test::bounds(row);
    world.sections.push_back(row);
    row.id = 2;
    world.sections.push_back(row);
    FrameOptions frame;
    frame.mesh_page_budget_kib = 14;
    frame.static_mesh_lod_error_pixels = .000001F;
    auto select = [&] { return cache.select(world, world.camera, 640, 480, frame); };
    device.set_optional_resources_enabled(false);
    auto const denied = select();
    EXPECT_EQ(denied.status.paging.fallback, MeshPageFallback::Admission);
    EXPECT_GT(denied.status.paging.admitted, 0U);
    EXPECT_EQ(denied.status.paging.resident, 0U);
    EXPECT_TRUE(denied.retry_admission);
    EXPECT_EQ(denied.choices[0].mesh, row.mesh);
    EXPECT_FALSE(denied.choices[0].pages);
    EXPECT_EQ(denied.status.paging.committed_bytes, 0U);
    device.set_optional_resources_enabled(true);
    frame.mesh_page_budget_kib = 1;
    auto const  pinned = select();
    auto const& base = pinned.status.paging;
    ASSERT_TRUE(pinned.choices[0].pages);
    ASSERT_EQ(pinned.choices[0].pages, pinned.choices[1].pages);
    ASSERT_EQ(base.page_rows, base.uploads * 2);
    ASSERT_GT(base.committed_bytes, base.staging_bytes);
    ASSERT_EQ(base.resident, 0U);
    auto const& ranges = *pinned.choices[0].pages;
    ASSERT_GT(ranges.size(), 1U);
    auto const& allocation = ranges.front()->resource->vertices;
    auto        address = allocation->GetGPUVirtualAddress();
    for (auto const& range : ranges) {
        auto const& resource = *range->resource;
        EXPECT_EQ(resource.vertices.Get(), allocation.Get());
        EXPECT_EQ(resource.indices.Get(), allocation.Get());
        EXPECT_EQ(resource.vertex_view.BufferLocation, address);
        EXPECT_EQ(resource.previous_vertex_view.BufferLocation, address);
        address += range->mesh->vertices.size() * sizeof(assets::MeshVertex);
        EXPECT_EQ(resource.index_view.BufferLocation, address);
        EXPECT_EQ(resource.index_view.SizeInBytes, range->mesh->indices.size() * sizeof(unsigned));
        address += resource.index_view.SizeInBytes;
    }
    EXPECT_EQ(address, allocation->GetGPUVirtualAddress() + base.staging_bytes);
    ASSERT_EQ(base.fallback, MeshPageFallback::DetailBudget);
    frame.mesh_page_budget_kib = 14;
    auto const  detailed = select();
    auto const& detail = detailed.status.paging;
    ASSERT_EQ(detail.resident, 1U);
    ASSERT_EQ(detail.loads, 1U);
    ASSERT_EQ(detailed.uploads.size(), 1U);
    ASSERT_EQ(detailed.uploads.front().staging_offset, 0U);
    EXPECT_EQ(detailed.uploads.front().bytes, detail.staging_bytes);
    EXPECT_EQ(detail.resident_bytes, detail.staging_bytes);
    EXPECT_GT(detail.requested_bytes, detail.resident_bytes);
    EXPECT_GT(detail.committed_bytes, base.committed_bytes);
    EXPECT_GE(detail.peak_bytes, detail.committed_bytes);
    std::cout << "Shared detail requested_B=" << detail.requested_bytes << " resident_B=" << detail.resident_bytes
              << " staging_B=" << detail.staging_bytes << " committed_B=" << detail.committed_bytes
              << " device_peak_B=" << detail.peak_bytes << " upload_group=" << detailed.uploads.front().group
              << " offset_B=" << detailed.uploads.front().staging_offset << " range_B=" << detailed.uploads.front().bytes << '\n';
    auto const& fine = *detailed.choices[0].pages;
    auto const& coarse = *pinned.choices[0].pages;
    for (std::size_t i = 0; i < coarse.size(); ++i) {
        auto const& draw = *fine[i];
        EXPECT_EQ(fine[i] != coarse[i], i == detailed.uploads.front().group);
        EXPECT_EQ(resources.find_mesh(*draw.mesh), draw.resource);
        auto const& vb = draw.resource->vertex_view;
        auto const& ib = draw.resource->index_view;
        EXPECT_EQ(vb.BufferLocation + vb.SizeInBytes, ib.BufferLocation);
        EXPECT_EQ(vb.SizeInBytes + ib.SizeInBytes, assets::mesh_geometry_bytes(*draw.mesh));
    }
    auto const stable = select();
    EXPECT_EQ(stable.choices, detailed.choices);
    EXPECT_TRUE(stable.uploads.empty());
    EXPECT_EQ(stable.status.paging.staging_bytes, 0U);
    frame.mesh_page_budget_kib = 1;
    auto const evicted = select();
    EXPECT_TRUE(evicted.uploads.empty());
    EXPECT_EQ(*evicted.choices.front().pages, coarse);
    device.set_optional_resources_enabled(false);
    frame.mesh_page_budget_kib = 14;
    auto const retry = select();
    // The earlier selection still owns this range. Denying growth must
    // neither prevent a live hit nor grant an unallocated second range.
    EXPECT_EQ(retry.status.paging.live_reuses, 1U);
    EXPECT_EQ(*retry.choices.front().pages, fine);
    EXPECT_TRUE(retry.uploads.empty());
    frame.mesh_page_budget_kib = 1024;
    auto const denied_growth = select();
    EXPECT_EQ(denied_growth.status.paging.fallback, MeshPageFallback::Admission);
    EXPECT_EQ(denied_growth.choices, retry.choices);
    EXPECT_TRUE(denied_growth.uploads.empty());
    device.set_optional_resources_enabled(true);
    frame.mesh_page_budget_kib = 1;
    frame.gpu_frustum_culling = frame.mesh_cluster_culling = true;
    auto const clustered_base = select();
    ASSERT_TRUE(clustered_base.choices.front().pages);
    ASSERT_EQ(clustered_base.status.paging.resident, 0U);
    frame.mesh_page_budget_kib = 1024;
    auto const clustered = select();
    ASSERT_TRUE(clustered.choices.front().pages);
    ASSERT_EQ(clustered.status.coarsened_sections, 0U);
    // The failed admission retained only the hierarchy. Add each unique
    // pinned and refined mesh once, including its CPU-only lookup tables.
    auto expected = denied.status.derived_bytes + clustered_base.status.paging.staging_bytes + clustered.status.paging.staging_bytes;
    expected += row.mesh->indices.size() / 3 * sizeof(unsigned);
    auto const& exact = *clustered.choices.front().pages;
    auto const& fallback = *clustered_base.choices.front().pages;
    ASSERT_EQ(exact.size(), fallback.size());
    for (std::size_t i = 0; i < exact.size(); ++i) {
        if (exact[i]->clusters) {
            expected += exact[i]->clusters->clusters.size() * sizeof(assets::MeshCluster);
        }
        if (fallback[i] != exact[i] && fallback[i]->clusters) {
            expected += fallback[i]->clusters->clusters.size() * sizeof(assets::MeshCluster);
        }
    }
    EXPECT_EQ(clustered.status.derived_bytes, expected);
    world.sections.resize(513, row);
    auto const overflow = select();
    EXPECT_EQ(overflow.status.paging.fallback, MeshPageFallback::RowLimit);
    EXPECT_FALSE(overflow.retry_admission);
    EXPECT_FALSE(overflow.choices.front().pages);
    EXPECT_TRUE(overflow.uploads.empty());

    // A source drawn exactly after row rejection cannot use a refinement.
    // The one page bought by 14 KiB must still reach a published source.
    frame.mesh_page_budget_kib = 14;
    frame.mesh_cluster_culling = false;
    frame.recover_mesh_detail = false;
    auto other = std::make_shared<assets::MeshAsset>(*row.mesh);
    ++other->source_primitive_index; // Keep identical page costs but distinct immutable producers.
    auto closer = row;
    closer.mesh = other;
    closer.primitive = static_cast<unsigned>(other->source_primitive_index);
    test::set_translation(closer, {0, 0, -4});
    closer.bounds = test::bounds(closer);
    auto compete = [&](std::size_t first, std::size_t second, bool shadows = false) {
        world.sections.assign(first, row);
        world.sections.insert(world.sections.end(), second, closer);
        for (std::size_t i = 0; i < world.sections.size(); ++i) {
            world.sections[i].id = i + 1;
        }
        MeshLodCache fresh(&resources); // No retained priority from a preceding selection.
        return fresh.select(world, world.camera, 640, 480, frame, {}, 0.F, false, {.shadow_maps = shadows});
    };
    // Both fit here. The nearer source wins the only refinement even
    // though its rows occur second. Its competitor was measured above.
    auto const both_fit = compete(1, 1);
    ASSERT_EQ(both_fit.choices.size(), 2U);
    ASSERT_EQ(both_fit.status.paging.resident, 1U);
    ASSERT_EQ(both_fit.status.paging.page_rows, 2 * ranges.size());
    ASSERT_TRUE(both_fit.choices.front().pages && both_fit.choices.back().pages);
    auto refined = [](auto const& draw) { return !draw->pinned; };
    ASSERT_TRUE(std::ranges::none_of(*both_fit.choices.front().pages, refined));
    ASSERT_EQ(std::ranges::count_if(*both_fit.choices.back().pages, refined), 1);

    auto const capacity = 4096U / ranges.size();
    ASSERT_GT(capacity, 1U);
    for (bool cumulative : {false, true}) {
        SCOPED_TRACE(cumulative ? "only the combined placements overflow" : "the nearer source alone overflows");
        auto const  first = cumulative ? capacity : 1U;
        auto const  second = cumulative ? 1U : capacity + 1U;
        auto const  limited = compete(first, second);
        auto const& pages = limited.status.paging;
        ASSERT_EQ(limited.choices.size(), first + second);
        ASSERT_EQ(pages.row_denied, 1U);
        EXPECT_EQ(pages.device_denied, 0U);
        EXPECT_EQ(pages.backing_denied, 0U);
        EXPECT_FALSE(limited.retry_admission);
        // Check the cut that actually fit without prescribing a global
        // priority between two sources that would each fit by themselves.
        bool const kept_first = limited.choices.front().pages != nullptr;
        ASSERT_TRUE(cumulative || kept_first);
        auto const& kept = kept_first ? limited.choices.front() : limited.choices.back();
        auto const& reference = kept_first ? fine : *both_fit.choices.back().pages;
        ASSERT_TRUE(kept.pages);
        EXPECT_EQ(pages.page_rows, (kept_first ? first : second) * ranges.size());
        EXPECT_EQ(pages.routing.admission, kept_first ? second : first);
        for (std::size_t i = 0; i < limited.choices.size(); ++i) {
            auto const& choice = limited.choices[i];
            if ((i < first) == kept_first) {
                EXPECT_EQ(choice.pages, kept.pages);
            } else {
                EXPECT_FALSE(choice.pages);
                EXPECT_EQ(choice.mesh, world.sections[i].mesh);
                ASSERT_TRUE(choice.cuts);
                EXPECT_EQ(choice.cuts->camera, GeometryCut::Source);
            }
        }
        EXPECT_EQ(pages.resident, 1U);
        EXPECT_EQ(pages.admitted, 1U);
        EXPECT_EQ(pages.requested_bytes, both_fit.status.paging.requested_bytes);
        if (kept_first) {
            EXPECT_EQ(pages.unmet_pages, detail.unmet_pages);
        }
        ASSERT_EQ(kept.pages->size(), reference.size());
        for (std::size_t i = 0; i < reference.size(); ++i) {
            EXPECT_EQ(kept.pages->at(i)->level, reference[i]->level);
        }
    }

    // The map already requires the first mesh's exact buffers. Recovering it
    // frees its rows and the second mesh now fits even though the page budget
    // is unchanged. The noncaster needs its own paid camera refinement.
    row.casts_shadows = true;
    closer.casts_shadows = false;
    frame.recover_mesh_detail = true;
    auto const  recovered = compete(capacity, 1U, true);
    auto const& freed = recovered.status.paging;
    EXPECT_EQ(freed.routing.recovered, capacity);
    EXPECT_EQ(freed.recovery_growth_bytes, 0U);
    EXPECT_EQ(freed.row_denied, 0U);
    EXPECT_EQ(freed.page_rows, ranges.size());
    EXPECT_EQ(freed.admitted, 1U);
    EXPECT_EQ(freed.resident, 1U);
    EXPECT_EQ(freed.requested_bytes, both_fit.status.paging.requested_bytes);
    ASSERT_TRUE(recovered.choices.back().pages);
    EXPECT_EQ(std::ranges::count_if(*recovered.choices.back().pages, refined), 1);

    // Neither grid can refine at 1 KiB. Both exact streams are already
    // required by the map, including the grid admitted only after the
    // first recovery frees its rows. Repeating A must not degrade B.
    closer.casts_shadows = true;
    frame.mesh_page_budget_kib = 1;
    for (auto copies : {std::size_t{1}, capacity}) {
        SCOPED_TRACE(copies);
        auto const  both = compete(copies, 1U, true);
        auto const& pages = both.status.paging;
        ASSERT_EQ(both.choices.size(), copies + 1U);
        EXPECT_EQ(pages.requested_bytes, both_fit.status.paging.requested_bytes);
        EXPECT_EQ(pages.recovery_growth_bytes, 0U);
        EXPECT_EQ(pages.routing.recovered, copies + 1U);
        EXPECT_EQ(pages.row_denied, 0U);
        EXPECT_EQ(pages.unmet_pages, 0U);
        EXPECT_EQ(pages.page_rows, 0U);
        auto const& last = both.choices.back();
        ASSERT_TRUE(last.cuts);
        EXPECT_EQ(last.cuts->camera, GeometryCut::Source);
        EXPECT_EQ(last.cuts->shadows, GeometryCut::Source);
        EXPECT_EQ(last.mesh, closer.mesh);
        EXPECT_FALSE(last.pages);
    }

    // A cold pin fails after row admission. B already has reusable pinned
    // pages, but was excluded from funding and recovery for this publication.
    // Do not slip a degraded cut into rows released by the allocation failure.
    frame.recover_mesh_detail = false;
    auto const retained = compete(0U, 1U, true);
    ASSERT_TRUE(retained.choices.back().pages);
    ASSERT_EQ(retained.status.paging.resident, 0U);
    auto cold = std::make_shared<assets::MeshAsset>(*row.mesh);
    cold->source_primitive_index += 2;
    row.mesh = cold;
    row.primitive = static_cast<unsigned>(cold->source_primitive_index);
    row.casts_shadows = false;
    frame.recover_mesh_detail = true;
    device.set_optional_resources_enabled(false);
    auto const failed = compete(capacity, 1U, true);
    device.set_optional_resources_enabled(true);
    EXPECT_TRUE(failed.retry_admission);
    EXPECT_EQ(failed.status.paging.device_denied, 1U);
    EXPECT_FALSE(failed.choices.front().pages);
    EXPECT_FALSE(failed.choices.back().pages);
    EXPECT_EQ(failed.status.paging.unmet_pages, 0U);
    auto const retry_cold = compete(capacity, 1U, true);
    EXPECT_FALSE(retry_cold.retry_admission);
    ASSERT_TRUE(retry_cold.choices.front().pages);
    EXPECT_FALSE(retry_cold.choices.back().pages);
    device.wait_idle();
}

TEST(RendererMeshLod, FixedPathCutIsIndependentOfProjectionAndCamera) {
    renderer::MeshLodCache cache;
    auto                   world = test::world();
    auto                   row = test::section(7);
    row.mesh = grid();
    row.bounds = test::bounds(row);
    world.sections = {row};
    renderer::FrameOptions authored;
    authored.path_transport = true;
    authored.path_mesh_error_m = 1.F;
    authored.static_mesh_lod_error_pixels = .1F;
    authored.mesh_page_budget_kib = 8192;
    auto frame = renderer::resolve_work_limits(authored);
    ASSERT_EQ(frame.mesh_page_budget_kib, 0U);
    EXPECT_EQ(frame.static_mesh_lod_error_pixels, 0.F);
    auto a = cache.select(world, world.camera, 640, 480, frame, {}, 0.F, true, {.rays = true});
    ASSERT_GT(a.choices.at(0).level, 0U);
    EXPECT_LE(a.status.maximum_error_m, frame.path_mesh_error_m);
    world.camera.position = {500, 300, -40};
    world.camera.yaw = 2.F;
    world.camera.vertical_fov_degrees = 35;
    auto b = cache.select(world, world.camera, 1920, 1080, frame, a.choices, 0.F, true, {.rays = true});
    EXPECT_EQ(a.choices, b.choices);
    authored.output = renderer::Output::PathReference;
    auto exact = renderer::resolve_work_limits(authored);
    EXPECT_EQ(exact.path_mesh_error_m, 0.F);
    EXPECT_FALSE(renderer::needs_mesh_lods(exact));
    authored.output = renderer::Output::Lighting;
    authored.path_transport = false;
    auto raster = renderer::resolve_work_limits(authored);
    EXPECT_EQ(raster.path_mesh_error_m, 0.F);
    EXPECT_EQ(raster.mesh_page_budget_kib, 8192U);
}

TEST(RendererMeshLod, OrthographicNearPlaneKeepsSourceDetail) {
    renderer::MeshLodCache cache;
    auto                   world = test::world();
    auto                   row = test::section(7);
    row.mesh = grid();
    row.bounds = test::bounds(row);
    world.sections = {row};
    auto& camera = world.camera;
    camera = {};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = camera.orthographic_height_m = 32.F;
    camera.near_distance_m = .125F;
    renderer::FrameOptions frame;
    frame.match_camera_geometry = true; // Exercise the same-cut comparison explicitly.
    frame.static_mesh_lod_error_pixels = 64.F;
    auto select = [&](bool rays) {
        return cache.select(world, camera, 640, 480, frame, {}, rays ? renderer::MeshLodWindow::turn_radians : 0.F, rays, {.rays = rays});
    };
    camera.position.z = -100.F;
    EXPECT_GT(select(false).choices.at(0).level, 0U);
    EXPECT_GT(select(true).choices.at(0).level, 0U);
    camera.position.z = 0.F;
    EXPECT_TRUE(std::isinf(renderer::mesh_projected_error(row, camera, 640, 480, 1.F)));
    EXPECT_TRUE(std::isinf(renderer::terrain_projected_error(row, camera, 640, 480, 1.F)));
    EXPECT_EQ(select(false).choices.at(0).level, 0U);
    EXPECT_EQ(select(true).choices.at(0).level, 0U);
    // Rotation-invariant reuse must protect the outer edge of the near
    // rectangle even though the camera origin lies outside the mesh.
    camera.position.x = row.bounds.max.x + 15.F;
    EXPECT_EQ(select(true).choices.at(0).level, 0U);
}

TEST(RendererMeshLod, InteractiveRayDetailIsRotationInvariant) {
    renderer::MeshLodCache cache;
    auto                   world = test::world();
    auto                   row = test::section(7);
    row.mesh = grid();
    row.bounds = test::bounds(row);
    world.sections = {row};
    renderer::FrameOptions frame;
    frame.match_camera_geometry = true; // Exercise the same-cut comparison explicitly.
    frame.static_mesh_lod_error_pixels = 8.F;
    world.camera.position = {0, 0, -200};
    auto select = [&] {
        return cache.select(world, world.camera, 640, 480, frame, {}, renderer::MeshLodWindow::turn_radians, true, {.rays = true});
    };
    auto distant = select();
    ASSERT_GT(distant.choices.at(0).level, 0U);
    world.camera.yaw = 3.14F;
    EXPECT_EQ(select().choices.at(0).mesh, distant.choices.at(0).mesh);
    world.camera.position = row.bounds.min;
    EXPECT_EQ(select().choices.at(0).level, 0U);
}

TEST(RendererMeshLodGpu, ExactInteractiveForestUsesStableSourceStreams) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = test::world();
    world.camera.position = {0, 0, -25};
    auto row = test::section(7);
    row.mesh = grid();
    row.bounds = test::bounds(row);
    world.sections = {row, row};
    world.sections.back().id = 8;
    FrameOptions frame;
    frame.mesh_page_budget_kib = 1024;
    frame.static_mesh_lod_error_pixels = .000001F;
    auto select = [&] { return cache.select(world, world.camera, 640, 480, frame, {}, MeshLodWindow::turn_radians, true); };
    auto exact = select();
    ASSERT_TRUE(exact.status.paging.fully_resident);
    EXPECT_EQ(exact.status.paging.routing.no_reduction, world.sections.size());
    EXPECT_EQ(exact.status.paging.routing.total(), world.sections.size());
    EXPECT_EQ(exact.status.paging.requested, 0U);
    EXPECT_EQ(exact.choices.front().mesh, row.mesh);
    EXPECT_FALSE(exact.choices.front().pages);
    EXPECT_TRUE(exact.uploads.empty());
    world.camera.position.z = 25;
    EXPECT_EQ(select().choices, exact.choices);
    frame.mesh_page_budget_kib = 1;
    auto bounded = select();
    EXPECT_FALSE(bounded.status.paging.fully_resident);
    EXPECT_EQ(bounded.status.paging.routing.paged, world.sections.size());
    EXPECT_TRUE(bounded.choices.front().pages);
    EXPECT_EQ(select().choices, bounded.choices);
    // Both visible placements share a funded page cut below the cost
    // of a separately aligned source vertex and index allocation.
    world.camera.position.z = -25;
    frame.mesh_page_budget_kib = 160;
    auto const  admitted = select();
    auto const& pages = admitted.status.paging;
    ASSERT_GT(pages.requested, 0U);
    EXPECT_EQ(pages.admitted, pages.requested);
    EXPECT_EQ(pages.resident, pages.requested);
    EXPECT_EQ(pages.routing.paged, world.sections.size());
    EXPECT_EQ(pages.routing.total(), world.sections.size());
    EXPECT_EQ(admitted.choices.front().pages, admitted.choices.back().pages);
    device.wait_idle();
}

TEST(RendererMeshLodGpu, SourceOnlyCameraMotion) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(384, 216);
    auto world = scene::geometry_fixture("geo-grid", 8192);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = 1.F;
    frame.mesh_page_budget_kib = 32768;
    viewer.set_capture_world(world, {&frame, 1});
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().eligible_sections, 0U);
    auto const initial = viewer.capture_visibility();
    auto       moved = world.camera;
    moved.yaw += 1.F;
    moved.position.x += 3.F;
    viewer.draw(moved, frame);
    EXPECT_EQ(viewer.mesh_lods().paging.preparation.select_ms, 0.);
    auto const actual = viewer.capture_visibility();
    EXPECT_NE(actual.identities, initial.identities);
    frame.static_mesh_lod_error_pixels = 2.F;
    viewer.draw(moved, frame);
    EXPECT_GT(viewer.mesh_lods().paging.preparation.select_ms, 0.);
    auto const rebuilt = viewer.capture_visibility();
    EXPECT_EQ(actual.identities, rebuilt.identities);
    EXPECT_EQ(actual.depth, rebuilt.depth);
    device.wait_idle();
}

TEST(RendererMeshLodGpu, ResidentThresholdPublication) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(512, 256);
    auto  world = scene::geometry_fixture("geo-relief");
    auto& camera = world.camera;
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 16;
    camera.orthographic_height_m = 8;
    auto frame = geometry_fixture_options(Output::VertexNormal);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    viewer.set_capture_world(world, {&frame, 1});
    viewer.draw(camera, frame);
    ASSERT_TRUE(viewer.mesh_lods().paging.fully_resident);
    auto const original = viewer.capture_source_hits();
    auto const normals = viewer.capture_linear(Output::VertexNormal);
    auto const count = [&] {
        auto const decisions = viewer.capture_culling_decisions();
        return std::ranges::count(decisions.rows, true, &CullingDecision::submitted);
    };
    auto const allocations = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::MeshPages).allocation_count; };
    auto const baseline = allocations();
    EXPECT_EQ(count(), 512);
    auto const check = [&] {
        auto const& pages = viewer.mesh_lods().paging;
        EXPECT_TRUE(pages.fully_resident);
        EXPECT_TRUE(pages.preparation.page_patch);
        EXPECT_EQ(pages.preparation.assemble_ms, 0.);
        EXPECT_EQ(pages.uploads, 0U);
        EXPECT_EQ(pages.staging_bytes, 0U);
        EXPECT_EQ(allocations(), baseline);
    };
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        viewer.draw(camera, frame, FrameExecution::Queued);
        auto const pending = device.last_submission();
        frame.static_mesh_lod_error_pixels = 128.F;
        viewer.prepare(camera, frame);
        check();
        EXPECT_FALSE(device.submission_complete(pending));
    });
    viewer.draw(camera, frame);
    EXPECT_EQ(count(), 1);
    for (float error : {.5F, .00001F}) {
        frame.static_mesh_lod_error_pixels = error;
        viewer.draw(camera, frame);
        check();
        EXPECT_EQ(viewer.mesh_lods().paging.visibility.header_bytes, 0U);
        EXPECT_EQ(viewer.mesh_lods().paging.visibility.payload_bytes, 0U);
        EXPECT_EQ(count(), error == .5F ? 380 : 512);
    }
    EXPECT_EQ(viewer.capture_source_hits(), original);
    EXPECT_EQ(viewer.capture_linear(Output::VertexNormal).pixels, normals.pixels);
    camera.orthographic_width_m = 32;
    camera.orthographic_height_m = 16;
    viewer.draw(camera, frame);
    check();
    EXPECT_EQ(count(), 512);
}

TEST(RendererMeshLodGpu, CrossPageCarrierReplacementPeak) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto const source = world.sections.front().mesh;
    auto const forest = assets::partition_virtual_geometry(source, assets::cook_virtual_geometry(source), 32);
    ASSERT_EQ(forest.pages.size(), 8U);
    ASSERT_FALSE(forest.ancestor_indices.empty());

    // Reconstruct packed sizes from unique source vertices, independently of
    // page byte estimates. Only the first page carries the upper forest.
    auto rounded = [](std::size_t size) {
        constexpr auto alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        return (size + alignment - 1) / alignment * alignment;
    };
    std::size_t pinned = 0, detail = 0, pinned_upper = 0, detail_upper = 0, detail_backing = 0;
    for (auto const& page : forest.pages) {
        ASSERT_EQ(page.fallback_level(), 1U);
        auto payload = [&](std::span<unsigned const> indices, std::size_t& upper) {
            std::set<unsigned> vertices(indices.begin(), indices.end());
            auto const         local = vertices.size() * sizeof(assets::MeshVertex) + indices.size_bytes();
            if (&page == &forest.pages.front()) {
                auto const count = vertices.size();
                vertices.insert(forest.ancestor_indices.begin(), forest.ancestor_indices.end());
                upper = (vertices.size() - count) * sizeof(assets::MeshVertex) + forest.ancestor_indices.size() * sizeof(unsigned);
                return local + upper;
            }
            return local;
        };
        pinned += payload(page.reductions.back().indices, pinned_upper);
        auto const bytes = payload(std::span(forest.fine_indices).subspan(page.bounds.first_index, page.bounds.index_count), detail_upper);
        detail += bytes;
        detail_backing += rounded(bytes);
    }
    auto const committed = rounded(pinned) + detail_backing;
    auto       memory = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::MeshPages); };
    auto       frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    viewer.set_capture_world(world, {&frame, 1});
    viewer.draw(world.camera, frame);
    auto check_full = [&](MeshPageStatus const& pages) {
        EXPECT_EQ(pages.resident, forest.pages.size());
        EXPECT_EQ(pages.pinned_bytes, pinned);
        EXPECT_EQ(pages.resident_bytes, detail);
        EXPECT_EQ(pages.ancestor_bytes, pinned_upper + detail_upper);
        EXPECT_EQ(pages.committed_bytes, committed);
        EXPECT_EQ(pages.allocation_slack_bytes, committed - pinned - detail);
    };
    check_full(viewer.mesh_lods().paging);
    device.wait_idle();
    ASSERT_EQ(memory().allocated_bytes, committed);
    test::run_with_gpu_held(device, [&] {
        viewer.draw(world.camera, frame, FrameExecution::Queued);
        auto const queued = device.last_submission();
        frame.mesh_page_budget_kib = 1;
        viewer.prepare(world.camera, frame);
        auto const& reduced = viewer.mesh_lods().paging;
        EXPECT_EQ(reduced.committed_bytes, rounded(pinned));
        EXPECT_EQ(reduced.pinned_bytes, pinned);
        EXPECT_EQ(reduced.ancestor_bytes, pinned_upper);
        EXPECT_EQ(reduced.resident_bytes, 0U);
        EXPECT_EQ(reduced.allocation_slack_bytes, rounded(pinned) - pinned);
        EXPECT_EQ(memory().pending_retirement_bytes, detail_backing);
        // Change the threshold to force fresh immutable detail commands and
        // streams while the GPU still holds the previous allocation set.
        frame.mesh_page_budget_kib = 32768;
        frame.static_mesh_lod_error_pixels = .5F;
        viewer.prepare(world.camera, frame);
        auto const& restored = viewer.mesh_lods().paging;
        check_full(restored);
        EXPECT_EQ(restored.staging_bytes, detail);
        auto const overlap = memory();
        EXPECT_FALSE(device.submission_complete(queued));
        // Both the old detail and the intermediate pinned draw have
        // deferred references. The pinned buffer is also part of the new
        // publication, so only old detail adds to the live allocation total.
        EXPECT_EQ(overlap.pending_retirement_bytes, detail_backing + rounded(pinned));
        EXPECT_EQ(overlap.allocated_bytes - overlap.pending_retirement_bytes, detail_backing);
        EXPECT_EQ(overlap.allocated_bytes, committed + detail_backing);
        EXPECT_EQ(overlap.peak_allocated_bytes, overlap.allocated_bytes);
        EXPECT_EQ(restored.peak_bytes, overlap.peak_allocated_bytes);
        std::cout << "carrier pinned=" << pinned << " detail=" << detail << " upper=" << restored.ancestor_bytes
                  << " slack=" << restored.allocation_slack_bytes << " retiring=" << overlap.pending_retirement_bytes
                  << " peak=" << overlap.peak_allocated_bytes << '\n';
    });
    viewer.draw(world.camera, frame);
    device.wait_idle();
    EXPECT_EQ(memory().pending_retirement_bytes, 0U);
    EXPECT_EQ(memory().allocated_bytes, committed);
}

TEST(RendererMeshLodGpu, FinalReaderReleasesSourceBehindQueuedFrame) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = scene::geometry_fixture("geo-relief");
    auto const&      source = *world.sections.front().mesh;
    world.sections.front().casts_shadows = true;
    auto& light = world.lights.emplace_back();
    light.entity = 40;
    light.kind = scene::LightKind::Point;
    light.position = {0, 0, -4};
    light.properties.range = 16;
    light.properties.intensity = 120;
    light.properties.shadows = true;
    for (bool maps_last : {true, false}) {
        SCOPED_TRACE(maps_last);
        auto     resources = std::make_shared<RenderResources>(device);
        Renderer view(device, test::shader_assets(), resources);
        view.resize(128, 80);
        FrameOptions frame;
        frame.technique = Technique::Hard;
        frame.paged_local_shadows = true;
        frame.ambient_occlusion = false;
        frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
        frame.static_mesh_lod_error_pixels = .001F;
        frame.mesh_page_budget_kib = 32768;
        auto publish = [&] { view.set_capture_world(world, {&frame, 1}); };
        publish();
        view.draw(world.camera, frame);
        ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
        ASSERT_TRUE(view.frame_plan().pass(Stage::LocalShadows).required);
        ASSERT_TRUE(view.frame_plan().pass(Stage::Probes).required);
        std::weak_ptr<RenderMesh> retained = resources->find_mesh(source);
        ASSERT_FALSE(retained.expired());
        if (maps_last)
            frame.diffuse_indirect = scene::DiffuseIndirect::Off;
        else
            frame.technique = Technique::Off;
        publish();
        view.draw(world.camera, frame);
        ASSERT_EQ(view.frame_plan().pass(Stage::LocalShadows).required, maps_last);
        ASSERT_EQ(view.frame_plan().pass(Stage::Probes).required, !maps_last);
        // The last ray reader can now reuse the map's indexed streams.
        // Both orders must keep them until the final reader leaves.
        EXPECT_FALSE(retained.expired());
        auto memory = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Geometry); };
        device.wait_idle();
        auto const baseline = memory();
        test::run_with_gpu_held(device, [&] {
            view.draw(world.camera, frame, FrameExecution::Queued);
            auto const queued = device.last_submission();
            frame.technique = Technique::Off;
            frame.diffuse_indirect = scene::DiffuseIndirect::Off;
            publish();
            EXPECT_FALSE(device.submission_complete(queued));
            EXPECT_TRUE(retained.expired());
            EXPECT_GT(baseline.allocated_bytes, 0U);
            EXPECT_GT(memory().pending_retirement_bytes, baseline.pending_retirement_bytes);
        });
        device.wait_idle();
        EXPECT_EQ(memory().pending_retirement_bytes, baseline.pending_retirement_bytes);
        EXPECT_EQ(memory().allocated_bytes, 0U);
        EXPECT_LT(memory().allocated_bytes, baseline.allocated_bytes);
        std::cout << "last_reader=" << (maps_last ? "maps" : "rays") << " geometry_before=" << baseline.allocated_bytes
                  << " geometry_after=" << memory().allocated_bytes << " retiring_after=" << memory().pending_retirement_bytes << '\n';
        view.draw(world.camera, frame);
        EXPECT_FALSE(view.frame_plan().pass(Stage::LocalShadows).required);
        EXPECT_FALSE(view.frame_plan().pass(Stage::Probes).required);
        EXPECT_FALSE(resources->find_mesh(source));
        EXPECT_GT(view.mesh_lods().paging.resident, 0U);
    }
}

TEST(RendererMeshLodGpu, IndependentPageSourcesShareOnlyExactContent) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     first(&resources), second(&resources);
    auto             world = test::world();
    world.camera.position = {0, 0, -25};
    auto row = test::section(7);
    row.mesh = grid();
    row.bounds = test::bounds(row);
    world.bounds = row.bounds;
    world.sections = {row, row};
    auto& copy = world.sections.back();
    copy.id = 8;
    copy.mesh = grid();
    ASSERT_NE(copy.mesh, row.mesh);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.static_mesh_lod_error_pixels = .000001F;
    frame.mesh_page_budget_kib = 14;
    auto       select = [&](MeshLodCache& cache) { return cache.select(world, world.camera, 640, 480, frame); };
    auto const both = select(first);
    ASSERT_TRUE(both.choices.front().pages);
    EXPECT_EQ(both.choices.front().pages, both.choices.back().pages);
    EXPECT_NE(both.choices.front().source, both.choices.back().source);
    EXPECT_EQ(both.choices.back().mesh, copy.mesh);
    world.sections.front().mesh = grid();
    auto const live = select(second);
    ASSERT_TRUE(live.choices.front().pages);
    EXPECT_EQ(*live.choices.front().pages, *both.choices.front().pages);
    EXPECT_TRUE(live.uploads.empty());
    // Outside all sampled windows. Identical sample hashes must still
    // distinguish changed attributes, index order and interpretation.
    for (unsigned change : {0U, 1U, 2U}) {
        auto changed = std::make_shared<assets::MeshAsset>(*row.mesh);
        if (!change)
            changed->vertices[10].color.x = .99F;
        else if (change == 1)
            std::swap(changed->indices[60], changed->indices[61]);
        else
            changed->tangent_texcoord = 0;
        copy.mesh = changed;
        auto const split = select(second);
        ASSERT_TRUE(split.choices.front().pages && split.choices.back().pages);
        EXPECT_NE(split.choices.front().pages->front()->resource, split.choices.back().pages->front()->resource);
        EXPECT_FALSE(split.uploads.empty());
        resources.prune();
    }
}

TEST(RendererMeshLodGpu, SharedPageGenerationAndAdmission) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     first(&resources), second(&resources);
    auto             world = test::world();
    world.camera.position = {0, 0, -25};
    auto row = test::section(7);
    row.mesh = grid();
    row.bounds = test::bounds(row);
    world.sections = {row};
    world.bounds = row.bounds;
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.static_mesh_lod_error_pixels = .000001F;
    auto select = [&](MeshLodCache& cache, unsigned kib) {
        frame.mesh_page_budget_kib = kib;
        return cache.select(world, world.camera, 640, 480, frame);
    };
    auto const pinned = select(first, 1);
    ASSERT_TRUE(pinned.choices.front().pages);
    device.set_optional_resources_enabled(false);
    auto const denied = select(first, 14);
    device.set_optional_resources_enabled(true);
    EXPECT_TRUE(denied.retry_admission);
    EXPECT_EQ(denied.choices, pinned.choices);
    auto const a = select(first, 14);
    auto const b = select(second, 14);
    ASSERT_EQ(a.status.paging.resident, 1U);
    ASSERT_EQ(b.status.paging.resident, 1U);
    ASSERT_TRUE(a.choices.front().pages && b.choices.front().pages);
    auto const& pages = *a.choices.front().pages;
    ASSERT_EQ(pages, *b.choices.front().pages);
    auto const detail = std::ranges::find_if(pages, [](auto const& draw) { return !draw->pinned; });
    ASSERT_NE(detail, pages.end());
    ASSERT_NE((*detail)->generation, 0U);
    auto stale = **detail;
    ++stale.generation;
    EXPECT_THROW(stale.apply_to(row), std::logic_error);
    EXPECT_EQ(row.mesh, world.sections.front().mesh);
    (*detail)->apply_to(row);
    EXPECT_EQ(row.mesh, (*detail)->mesh);
}

static void shared_readers_in_flight(bool cross_page) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         first(device, test::shader_assets(), resources);
    Renderer         second(device, test::shader_assets(), resources);
    auto             world = scene::geometry_fixture("geo-relief");
    auto             frame = geometry_fixture_options(Output::SurfaceId);
    if (cross_page) {
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    } else {
        world = test::world();
        world.camera.position = {0, 0, -25};
        auto row = test::section(7);
        row.mesh = grid();
        row.material.double_sided = true;
        row.bounds = test::bounds(row);
        world.sections = {row};
        world.bounds = row.bounds;
    }
    // Both height fields must cover every sample, independent of the cut.
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    auto pinned = frame;
    pinned.mesh_page_budget_kib = 1;
    auto memory = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::MeshPages); };
    for (auto* view : {&first, &second}) {
        view->resize(512, 256);
        view->set_capture_world(world, {&pinned, 1});
        view->draw(world.camera, pinned);
        ASSERT_EQ(view->mesh_lods().paging.resident, 0U);
    }
    auto const base = first.capture_surface_ids().pixels;
    ASSERT_EQ(base.size(), 512U * 256U);
    ASSERT_TRUE(std::ranges::all_of(base, [&](auto id) { return id == world.sections.front().id; }));
    auto const base_depth = first.capture_visibility().depth;
    EXPECT_EQ(second.capture_surface_ids().pixels, base);
    device.wait_idle();
    auto const pinned_bytes = memory().allocated_bytes;
    ASSERT_EQ(pinned_bytes, first.mesh_lods().paging.committed_bytes);
    ASSERT_GT(pinned_bytes, 0U);

    // Both views request promotion before either draws. Cancel the first
    // request before submission. The second must retain usable detail.
    first.prepare(world.camera, frame);
    auto const full = first.mesh_lods().paging;
    ASSERT_GT(full.resident, 0U);
    ASSERT_EQ(full.ancestor_bytes > 0, cross_page);
    if (cross_page) {
        MeshLodCache wide(resources.get()), narrow(resources.get());
        auto const   limit = device.optional_growth_limit();
        device.set_optional_growth_limit(0);
        auto const a = wide.select(world, world.camera, 512, 256, frame, {}, MeshLodWindow::turn_radians);
        auto const b = narrow.select(world, world.camera, 256, 128, frame, {}, MeshLodWindow::turn_radians);
        device.set_optional_growth_limit(limit);
        ASSERT_TRUE(a.choices.front().pages && b.choices.front().pages);
        EXPECT_TRUE(a.uploads.empty() && b.uploads.empty());
        EXPECT_EQ(a.status.paging.resident, full.resident);
        EXPECT_EQ(b.status.paging.resident, full.resident);
        bool specialized = false;
        for (std::size_t i = 0; i < a.choices.front().pages->size(); ++i) {
            auto const& left = a.choices.front().pages->at(i);
            auto const& right = b.choices.front().pages->at(i);
            EXPECT_EQ(left->resource, right->resource);
            EXPECT_EQ(left->generation, right->generation);
            if (left->clusters && right->clusters) {
                ASSERT_EQ(left->clusters->clusters.size(), right->clusters->clusters.size());
                for (std::size_t j = 0; j < left->clusters->clusters.size(); ++j) {
                    auto const distance = left->clusters->clusters[j].refine_below_w;
                    if (distance > 0) {
                        EXPECT_FLOAT_EQ(distance, 2.F * right->clusters->clusters[j].refine_below_w);
                        specialized = true;
                    }
                }
            }
        }
        EXPECT_TRUE(specialized);
    }
    second.prepare(world.camera, frame);
    EXPECT_EQ(memory().allocated_bytes, full.committed_bytes);
    first.prepare(world.camera, pinned);
    second.draw(world.camera, frame);
    auto const reference = second.capture_surface_ids().pixels;
    EXPECT_EQ(reference, base);
    auto const detail_depth = second.capture_visibility().depth;
    EXPECT_NE(detail_depth, base_depth);
    first.draw(world.camera, pinned);
    EXPECT_EQ(first.capture_surface_ids().pixels, base);
    EXPECT_EQ(first.capture_visibility().depth, base_depth);
    first.draw(world.camera, frame);
    EXPECT_EQ(first.capture_surface_ids().pixels, reference);
    EXPECT_EQ(first.capture_visibility().depth, detail_depth);
    device.wait_idle();
    ASSERT_EQ(memory().allocated_bytes, full.committed_bytes);
    test::run_with_gpu_held(device, [&] {
        second.draw(world.camera, frame, FrameExecution::Queued);
        auto const queued = device.last_submission();
        first.prepare(world.camera, pinned);
        second.prepare(world.camera, pinned);
        EXPECT_EQ(memory().allocated_bytes, full.committed_bytes);
        EXPECT_GT(memory().pending_retirement_bytes, 0U);
        first.prepare(world.camera, frame);
        second.prepare(world.camera, frame);
        EXPECT_FALSE(device.submission_complete(queued));
        auto const overlap = memory();
        EXPECT_LE(overlap.peak_allocated_bytes, 2 * full.committed_bytes - pinned_bytes);
        std::cout << "shared pages cross=" << cross_page << " pinned=" << pinned_bytes << " full=" << full.committed_bytes
                  << " peak=" << overlap.peak_allocated_bytes << " pending=" << overlap.pending_retirement_bytes << '\n';
    });
    EXPECT_THROW(static_cast<void>(second.capture_surface_ids()), std::logic_error);
    for (auto* view : {&second, &first}) {
        view->draw(world.camera, frame);
        EXPECT_EQ(view->capture_surface_ids().pixels, reference);
        EXPECT_EQ(view->capture_visibility().depth, detail_depth);
    }
    device.wait_idle();
    EXPECT_EQ(memory().pending_retirement_bytes, 0U);
    EXPECT_EQ(memory().allocated_bytes, full.committed_bytes);
}

TEST(RendererMeshLodGpu, SharedReadersInFlightLocal) { shared_readers_in_flight(false); }

TEST(RendererMeshLodGpu, SharedReadersInFlightCrossPage) { shared_readers_in_flight(true); }

TEST(RendererMeshLodGpu, StreamingFocusTransfersBetweenPagesAndMips) {
    using namespace renderer;
    using graphics::MemorySubsystem;
    graphics::Device device(test::validation());
    auto const       initial = device.gpu_memory_snapshot();
    if (initial.local && initial.local->headroom_bytes() < (128ULL << 20)) {
        GTEST_SKIP() << "Requires headroom to isolate the streaming allocation ceiling";
    }
    struct Restore {
        graphics::Device& device;
        std::uint64_t     limit;
        ~Restore() { device.set_streaming_allocation_limit(limit); }
    } restore{device, initial.streaming.limit_bytes};
    auto     resources = std::make_shared<RenderResources>(device);
    Renderer geometry(device, test::shader_assets(), resources);
    Renderer texture(device, test::shader_assets(), resources);
    auto     world = test::world();
    auto&    row = world.sections.emplace_back(test::section(7));
    row.mesh = grid();
    row.material.double_sided = true;
    row.material.normal_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 128)})});
    row.material.normal_texture.transform.scale = {3.F, 3.F};
    row.bounds = world.bounds = test::bounds(row);
    auto& far_view = world.camera;
    far_view.position = {0, 0, -25};
    far_view.projection_kind = scene::CameraProjection::Orthographic;
    far_view.orthographic_width_m = far_view.orthographic_height_m = 14;
    auto near_view = far_view;
    near_view.orthographic_width_m = near_view.orthographic_height_m = 1;
    FrameOptions coarse{.technique = Technique::Off, .output = Output::Lighting, .ambient_occlusion = false};
    coarse.static_mesh_lod_error_pixels = .000001F;
    coarse.mesh_page_budget_kib = 1;
    coarse.material_mip_upload_kib = 4096;
    coarse.material_gpu_budget_mib = coarse.material_cpu_budget_mib = 8;
    auto detail = coarse;
    detail.mesh_page_budget_kib = 14;
    auto const check_coverage = [&](Renderer& view) {
        auto const ids = view.capture_surface_ids().pixels;
        ASSERT_EQ(ids.size(), 129U * 129U);
        EXPECT_TRUE(std::ranges::all_of(ids, [](auto id) { return id == 7; }));
    };
    auto const allocated = [&](MemorySubsystem group) { return device.gpu_memory_snapshot().subsystem(group).allocated_bytes; };
    for (auto* view : {&geometry, &texture}) {
        view->resize(129, 129);
        view->set_interactive_world(world, coarse);
        view->draw(far_view, coarse);
        ASSERT_NO_FATAL_FAILURE(check_coverage(*view));
        ASSERT_EQ(view->mesh_lods().paging.resident, 0U);
        ASSERT_EQ(view->material_mips().resident_mip, 3U);
    }
    device.wait_idle();
    auto const pinned = allocated(MemorySubsystem::MeshPages);
    ASSERT_GT(pinned, 0U);
    ASSERT_EQ(pinned, geometry.mesh_lods().paging.committed_bytes);
    auto const baseline = allocated(MemorySubsystem::Materials);
    // Measure the actual native suffix or mapped heap. D3D12 alignment
    // and the packed tail can differ from the 512² RGBA8 prefix payload.
    texture.prepare(near_view, coarse);
    ASSERT_EQ(texture.material_mips().requested_mip, 0U);
    ASSERT_EQ(texture.material_mips().pending, 1U);
    device.wait_idle();
    texture.prepare(near_view, coarse);
    ASSERT_EQ(texture.material_mips().resident_mip, 0U);
    auto const promotion = allocated(MemorySubsystem::Materials) - baseline;
    ASSERT_GE(promotion, 512U * 512U * 4U);
    texture.prepare(far_view, coarse);
    device.wait_idle();
    ASSERT_EQ(allocated(MemorySubsystem::Materials), baseline);
    auto const limit = pinned + promotion;
    device.set_streaming_allocation_limit(limit);
    auto const memory = [&] { return device.gpu_memory_snapshot().streaming; };
    EXPECT_EQ(memory().allocated_bytes, pinned);
    geometry.set_viewport_focused(true);
    geometry.draw(far_view, detail);
    ASSERT_EQ(geometry.mesh_lods().paging.resident, 1U);
    // Keep the zoomed reader on the same visible page as the wide reader.
    // A turn window can reach that page even when a centered zoom cannot.
    ASSERT_EQ(geometry.mesh_page_uploads().size(), 1U);
    auto const  hierarchy = assets::build_mesh_pages(row.mesh);
    auto const& page = hierarchy.pages.at(geometry.mesh_page_uploads().front().group).bounds;
    near_view.position.x = (page.min.x + page.max.x) * .5F;
    near_view.position.y = (page.min.y + page.max.y) * .5F;
    auto const full = allocated(MemorySubsystem::MeshPages);
    ASSERT_GT(full, pinned);
    ASSERT_LE(full, limit);
    auto const fine_depth = geometry.capture_visibility().depth;
    texture.draw(far_view, detail);
    EXPECT_EQ(texture.capture_visibility().depth, fine_depth);
    EXPECT_EQ(allocated(MemorySubsystem::MeshPages), full);
    device.wait_idle();

    // A focused view that wants both refinements must retain the shared
    // page. Releasing the other reader could not free that allocation.
    texture.set_viewport_focused(true);
    texture.prepare(near_view, detail);
    EXPECT_EQ(texture.mesh_lods().paging.resident, 1U);
    EXPECT_TRUE(texture.mesh_page_uploads().empty());
    EXPECT_EQ(texture.material_mips().gpu_admission_blocked, 1U);
    geometry.draw(far_view, detail);
    EXPECT_EQ(geometry.mesh_lods().paging.resident, 1U);
    EXPECT_EQ(geometry.capture_visibility().depth, fine_depth);
    EXPECT_EQ(memory().allocated_bytes, full);

    // Transfer focus. The focused reader drops its own geometry lease
    // first. The other reader's queued draw still owns the detail page.
    test::run_with_gpu_held(device, [&] {
        geometry.draw(far_view, detail, FrameExecution::Queued);
        auto const fence = device.last_submission();
        texture.prepare(near_view, coarse);
        EXPECT_EQ(texture.material_mips().gpu_admission_blocked, 1U);
        EXPECT_EQ(texture.material_mips().pending, 0U);
        geometry.prepare(far_view, detail);
        EXPECT_EQ(geometry.mesh_lods().paging.resident, 0U);
        EXPECT_GT(memory().pending_retirement_bytes, 0U);
        EXPECT_EQ(memory().allocated_bytes, full);
        texture.prepare(near_view, coarse);
        EXPECT_EQ(texture.material_mips().resident_mip, 3U);
        EXPECT_EQ(texture.material_mips().gpu_admission_blocked, 1U);
        EXPECT_FALSE(device.submission_complete(fence));
    });
    device.wait_idle();
    EXPECT_EQ(memory().allocated_bytes, pinned);
    EXPECT_EQ(memory().pending_retirement_bytes, 0U);
    texture.prepare(near_view, coarse);
    EXPECT_EQ(texture.material_mips().pending, 1U);
    device.wait_idle();
    texture.draw(near_view, coarse);
    ASSERT_NO_FATAL_FAILURE(check_coverage(texture));
    EXPECT_EQ(texture.material_mips().resident_mip, 0U);
    EXPECT_EQ(memory().allocated_bytes, limit);
    auto const uploaded = geometry.material_mips().uploaded_bytes;
    geometry.prepare(near_view, coarse);
    EXPECT_EQ(geometry.material_mips().resident_mip, 0U);
    EXPECT_EQ(geometry.material_mips().uploaded_bytes, uploaded);
    EXPECT_EQ(memory().allocated_bytes, limit);
    geometry.draw(far_view, detail);
    ASSERT_NO_FATAL_FAILURE(check_coverage(geometry));
    EXPECT_NE(geometry.capture_visibility().depth, fine_depth);
    EXPECT_EQ(geometry.mesh_lods().paging.resident, 0U);
    EXPECT_GT(geometry.mesh_lods().paging.device_denied, 0U);
    EXPECT_EQ(texture.material_mips().resident_mip, 0U);
    // Reverse the competition. Both share the promoted texture, and
    // the focused geometry request needs the old mip range retired.
    geometry.set_viewport_focused(true);
    texture.set_viewport_focused(false);
    geometry.prepare(far_view, detail);
    texture.prepare(near_view, coarse);
    EXPECT_EQ(texture.material_mips().requested_mip, 0U);
    EXPECT_EQ(texture.material_mips().resident_mip, 3U);
    geometry.prepare(far_view, detail);
    device.wait_idle();
    geometry.draw(far_view, detail);
    EXPECT_EQ(geometry.mesh_lods().paging.resident, 1U);
    EXPECT_EQ(geometry.capture_visibility().depth, fine_depth);
    EXPECT_EQ(memory().allocated_bytes, full);
    EXPECT_LE(memory().peak_allocated_bytes, limit);
    EXPECT_GT(memory().denials, 0U);

    // Reversing preparation order with room for both must recover detail
    // without transferring focus or re-uploading the existing page.
    device.set_streaming_allocation_limit(full + promotion);
    texture.prepare(near_view, detail);
    ASSERT_EQ(texture.material_mips().pending, 1U);
    device.wait_idle();
    texture.draw(near_view, detail);
    EXPECT_EQ(texture.material_mips().resident_mip, 0U);
    EXPECT_EQ(texture.mesh_lods().paging.resident, 1U);
    geometry.draw(far_view, detail);
    EXPECT_EQ(geometry.capture_visibility().depth, fine_depth);
    EXPECT_EQ(memory().allocated_bytes, full + promotion);
    EXPECT_EQ(memory().peak_allocated_bytes, full + promotion);

    auto const check_binding = [&](unsigned mip) {
        auto const textures = texture.footprints().textures;
        ASSERT_EQ(textures.size(), 1U);
        ASSERT_TRUE(textures.front().stream);
        EXPECT_EQ(textures.front().stream->resident, mip);
        EXPECT_EQ(textures.front().levels, 10U - mip);
    };
    // A background upload can lose funding by yielding on the next frame
    // or by pausing before that frame. Both must protect the submitted copy.
    enum class Handoff { Yield, Pause, PauseStrip };
    for (auto const handoff : {Handoff::Yield, Handoff::PauseStrip, Handoff::Pause}) {
        bool const pause = handoff != Handoff::Yield;
        bool const strip = handoff == Handoff::PauseStrip;
        SCOPED_TRACE(strip ? "paused strip" : pause ? "paused uploader" : "yielding uploader");
        texture.prepare(far_view, coarse);
        geometry.prepare(far_view, coarse);
        device.wait_idle();
        ASSERT_EQ(memory().allocated_bytes, pinned);
        device.set_streaming_allocation_limit(limit);
        auto const stale = geometry.material_mips().stale;
        auto       upload_options = coarse;
        if (strip) {
            // Mip 2 is 128 x 128 RGBA8. Submit only its first 32 rows.
            upload_options.material_mip_upload_kib = 16;
        }
        test::run_with_gpu_held(device, [&] {
            auto const before = texture.material_mips().uploaded_bytes;
            texture.prepare(near_view, upload_options);
            EXPECT_EQ(texture.material_mips().pending, 1U);
            EXPECT_EQ(texture.material_mips().admitted_mip, strip ? 2U : 0U);
            auto const upload = device.last_submission();
            auto const charged = memory().allocated_bytes;
            if (strip) {
                // No peer observes this upload. Measure the actual backing
                // since native suffixes and sparse tails can differ.
                EXPECT_EQ(texture.material_mips().uploaded_bytes - before, 16U << 10);
                EXPECT_GT(charged, pinned);
                EXPECT_LE(charged, limit);
            } else {
                EXPECT_EQ(charged, limit);
                geometry.prepare(far_view, detail);
                EXPECT_GT(geometry.mesh_lods().paging.device_denied, 0U);
            }
            if (pause) {
                texture.withdraw_residency_demand();
            } else {
                texture.prepare(near_view, coarse);
                EXPECT_EQ(texture.material_mips().pressure_reduced, 1U);
            }
            check_binding(3U);
            EXPECT_FALSE(device.submission_complete(upload));
            EXPECT_EQ(memory().allocated_bytes, charged);
        });
        device.wait_idle();
        if (pause) {
            // No reader should need to poll this stream to retire unbound work.
            EXPECT_EQ(memory().allocated_bytes, pinned);
            EXPECT_EQ(memory().pending_retirement_bytes, 0U);
        }
        // Only the focused reader runs after completion. Allow one prepare
        // and one draw to recover the page.
        geometry.prepare(far_view, detail);
        EXPECT_EQ(geometry.material_mips().resident_mip, 3U);
        EXPECT_EQ(geometry.material_mips().pending, 0U);
        if (!pause) {
            EXPECT_EQ(geometry.material_mips().stale, stale + 1);
        }
        device.wait_idle();
        geometry.draw(far_view, detail);
        EXPECT_EQ(geometry.mesh_lods().paging.resident, 1U);
        EXPECT_EQ(geometry.capture_visibility().depth, fine_depth);
        ASSERT_NO_FATAL_FAILURE(check_binding(3U));
        ASSERT_EQ(memory().allocated_bytes, full);
    }

    // Resume the background view with higher subsystem priority.
    // Neither viewport changes its requested detail during the handoff.
    auto const saved = device.gpu_memory_snapshot().residency.policy;
    auto       policy = saved;
    policy.budgets[static_cast<std::size_t>(MemorySubsystem::Materials)].priority = 2;
    // Releasing geometry cannot help this texture fit its own hard ceiling.
    auto& materials = policy.budgets[static_cast<std::size_t>(MemorySubsystem::Materials)];
    materials.hard_bytes = baseline + promotion - 1;
    device.set_residency_policy(policy);
    texture.prepare(near_view, coarse);
    EXPECT_EQ(texture.material_mips().requested_mip, 0U);
    EXPECT_EQ(texture.material_mips().gpu_admission_blocked, 1U);
    geometry.prepare(far_view, detail);
    EXPECT_EQ(geometry.mesh_lods().paging.resident, 1U);
    EXPECT_EQ(memory().allocated_bytes, full);

    materials.hard_bytes = UINT64_MAX;
    device.set_residency_policy(policy);
    texture.prepare(near_view, coarse);
    EXPECT_EQ(texture.material_mips().gpu_admission_blocked, 1U);
    geometry.prepare(far_view, detail);
    EXPECT_EQ(geometry.mesh_lods().paging.resident, 0U);
    device.wait_idle();
    texture.prepare(near_view, coarse);
    device.wait_idle();
    texture.draw(near_view, coarse);
    geometry.draw(far_view, detail);
    texture.prepare(near_view, coarse);
    EXPECT_EQ(texture.material_mips().resident_mip, 0U);
    ASSERT_NO_FATAL_FAILURE(check_binding(0U));
    EXPECT_EQ(memory().allocated_bytes, limit);
    EXPECT_EQ(geometry.mesh_lods().paging.resident, 0U);
    ASSERT_NO_FATAL_FAILURE(check_coverage(geometry));

    texture.set_viewport_focused(true);
    policy.budgets[static_cast<std::size_t>(MemorySubsystem::MeshPages)].priority = 3;
    device.set_residency_policy(policy);
    geometry.prepare(far_view, detail);
    texture.prepare(near_view, coarse);
    EXPECT_EQ(texture.material_mips().resident_mip, 3U);
    geometry.prepare(far_view, detail);
    device.wait_idle();
    geometry.draw(far_view, detail);
    EXPECT_EQ(geometry.capture_visibility().depth, fine_depth);
    EXPECT_EQ(memory().allocated_bytes, full);
    device.set_residency_policy(saved);
}

TEST(RendererMeshLodGpu, QueuedStreamingReadersCompeteWithRequiredRendererGrowth) {
    using namespace renderer;
    using graphics::MemorySubsystem;
    graphics::Device device(test::validation());
    auto const       initial_memory = device.gpu_memory_snapshot();
    if (initial_memory.local && initial_memory.local->headroom_bytes() < (128ULL << 20)) {
        GTEST_SKIP() << "Requires headroom for two renderer views";
    }
    struct RestorePolicy {
        graphics::Device&         device;
        graphics::ResidencyPolicy saved;
        ~RestorePolicy() { device.set_residency_policy(saved); }
    } restore{device, initial_memory.residency.policy};

    Renderer streaming(device, test::shader_assets());
    auto     world = test::world();
    auto&    row = world.sections.emplace_back(test::section(7));
    row.mesh = grid();
    row.material.double_sided = true;
    row.material.normal_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 128)})});
    row.material.normal_texture.transform.scale = {3.F, 3.F};
    row.bounds = world.bounds = test::bounds(row);
    auto& far_view = world.camera;
    far_view.position = {0, 0, -25};
    far_view.projection_kind = scene::CameraProjection::Orthographic;
    far_view.orthographic_width_m = far_view.orthographic_height_m = 14.F;
    auto near_view = far_view;
    near_view.orthographic_width_m = near_view.orthographic_height_m = 1.F;
    FrameOptions detail{.technique = Technique::Off, .output = Output::Lighting, .ambient_occlusion = false};
    detail.static_mesh_lod_error_pixels = .000001F;
    detail.mesh_page_budget_kib = 14;
    detail.material_mip_upload_kib = 4096;
    detail.material_gpu_budget_mib = detail.material_cpu_budget_mib = 8;
    streaming.resize(129, 129);
    streaming.set_interactive_world(world, detail);
    streaming.draw(far_view, detail);
    ASSERT_EQ(streaming.material_mips().resident_mip, 3U);
    streaming.prepare(near_view, detail);
    ASSERT_EQ(streaming.material_mips().pending, 1U);
    device.wait_idle();
    streaming.draw(near_view, detail);
    ASSERT_EQ(streaming.material_mips().resident_mip, 0U);
    ASSERT_EQ(streaming.mesh_lods().paging.resident, 1U);
    auto const streamed_ids = streaming.capture_surface_ids().pixels;
    ASSERT_EQ(streamed_ids.size(), 129U * 129U);
    ASSERT_TRUE(std::ranges::all_of(streamed_ids, [](auto id) { return id == 7; }));

    auto const level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto const expanded = scene::extract_render_world(level.document, level.assets);
    ASSERT_EQ(expanded.lights.size(), 2U);
    auto room = expanded;
    room.lights.pop_back();
    auto shadows = frame_options(level.render_settings);
    shadows.technique = Technique::Hard;
    shadows.ambient_occlusion = false;
    auto rays = shadows;
    rays.technique = Technique::RayTraced;
    rays.ray_build.gpu_binary = false;
    auto const frames = std::array{shadows, rays};
    Renderer   challenger(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, rays.ray_geometry_mode, rays.ray_build);
    challenger.resize(160, 120);
    challenger.set_capture_world(room, std::span(&shadows, 1), false);
    challenger.draw(room.camera, shadows);
    auto const original = challenger.capture_linear();
    auto const preview = challenger.preview_texture();
    auto const resident_shadow_pages = challenger.local_shadow_pages().resident_pages;
    auto const revision = challenger.world_revision();
    ASSERT_GT(resident_shadow_pages, 0U);
    ASSERT_NE(preview.resource, nullptr);
    device.wait_idle();
    constexpr auto              ray_domain = static_cast<std::size_t>(MemorySubsystem::RayTracing);
    constexpr auto              shadow_domain = static_cast<std::size_t>(MemorySubsystem::Shadows);
    constexpr auto              frame_domain = static_cast<std::size_t>(MemorySubsystem::FrameTargets);
    constexpr auto              upload_domain = static_cast<std::size_t>(MemorySubsystem::Upload);
    constexpr auto              staging_bytes = 20ULL << 20; // Must grow beyond pooled slot capacity.
    graphics::GpuMemorySnapshot live, retiring;
    test::run_with_gpu_held(device, [&] {
        streaming.draw(near_view, detail, FrameExecution::Queued);
        auto const fence = device.last_submission();
        live = device.gpu_memory_snapshot();
        ASSERT_GT(live.subsystem(MemorySubsystem::MeshPages).allocated_bytes, 0U);
        ASSERT_GT(live.subsystem(MemorySubsystem::Materials).allocated_bytes, 0U);
        ASSERT_EQ(live.streaming.pending_retirement_bytes, 0U);
        auto policy = restore.saved;
        policy.backing_limit_bytes = live.backing_bytes;
        device.set_residency_policy(policy);
        EXPECT_THROW(static_cast<void>(device.stage_upload(staging_bytes)), graphics::GpuResourceOutOfMemory);
        EXPECT_THROW(challenger.resize(176, 128), graphics::GpuResourceOutOfMemory);
        EXPECT_THROW(challenger.set_capture_world(expanded, std::span(&shadows, 1), false), graphics::GpuResourceOutOfMemory);
        // A BVH stream can fit in existing physical blocks. Use its range
        // budget to force denial even on adapters with enough pooled slack.
        policy.budgets[ray_domain].hard_bytes = live.subsystem(MemorySubsystem::RayTracing).allocated_bytes;
        device.set_residency_policy(policy);
        EXPECT_THROW(challenger.set_capture_world(room, frames), graphics::GpuResourceOutOfMemory);
        auto const denied = device.gpu_memory_snapshot();
        EXPECT_EQ(denied.backing_bytes, live.backing_bytes);
        for (auto const domain : {frame_domain, shadow_domain, ray_domain, upload_domain}) {
            EXPECT_EQ(denied.residency.denied[domain], live.residency.denied[domain] + 1U);
            EXPECT_EQ(denied.subsystems[domain].allocated_bytes, live.subsystems[domain].allocated_bytes);
        }
        EXPECT_EQ(challenger.preview_texture().resource, preview.resource);
        EXPECT_EQ(challenger.world_revision(), revision);
        EXPECT_TRUE(challenger.ray_mesh_layouts().empty());
        device.set_residency_policy(restore.saved);
        auto coarse = detail;
        coarse.mesh_page_budget_kib = 1;
        streaming.prepare(far_view, coarse);
        EXPECT_EQ(streaming.material_mips().resident_mip, 3U);
        EXPECT_EQ(streaming.mesh_lods().paging.resident, 0U);
        retiring = device.gpu_memory_snapshot();
        EXPECT_GT(retiring.subsystem(MemorySubsystem::MeshPages).pending_retirement_bytes,
                  live.subsystem(MemorySubsystem::MeshPages).pending_retirement_bytes);
        EXPECT_GT(retiring.subsystem(MemorySubsystem::Materials).pending_retirement_bytes,
                  live.subsystem(MemorySubsystem::Materials).pending_retirement_bytes);
        EXPECT_EQ(retiring.subsystem(MemorySubsystem::Materials).allocated_bytes,
                  live.subsystem(MemorySubsystem::Materials).allocated_bytes);
        EXPECT_GE(retiring.streaming.allocated_bytes, live.streaming.allocated_bytes);
        EXPECT_FALSE(device.submission_complete(fence));
    });
    device.wait_idle();
    auto const drained = device.gpu_memory_snapshot();
    EXPECT_EQ(drained.streaming.pending_retirement_bytes, 0U);
    EXPECT_LT(drained.subsystem(MemorySubsystem::MeshPages).allocated_bytes,
              retiring.subsystem(MemorySubsystem::MeshPages).allocated_bytes);
    EXPECT_LT(drained.subsystem(MemorySubsystem::Materials).allocated_bytes,
              retiring.subsystem(MemorySubsystem::Materials).allocated_bytes);
    {
        auto       staging = device.stage_upload(staging_bytes);
        auto const staged = device.gpu_memory_snapshot();
        EXPECT_GE(staged.backing_bytes, drained.backing_bytes + staging_bytes);
        EXPECT_GE(staged.subsystems[upload_domain].allocated_bytes, drained.subsystems[upload_domain].allocated_bytes + staging_bytes);
    }
    challenger.draw(room.camera, shadows);
    EXPECT_EQ(challenger.local_shadow_pages().resident_pages, resident_shadow_pages);
    EXPECT_EQ(challenger.capture_linear().pixels, original.pixels);

    challenger.resize(176, 128);
    challenger.set_capture_world(expanded, frames);
    challenger.draw(expanded.camera, shadows);
    EXPECT_GT(challenger.local_shadow_pages().resident_pages, resident_shadow_pages);
    EXPECT_EQ(challenger.preview_texture().width, 176U);
    EXPECT_EQ(challenger.preview_texture().height, 128U);
    challenger.draw(expanded.camera, rays);
    EXPECT_TRUE(challenger.frame_plan().trace_local_shadows);
    EXPECT_TRUE(std::ranges::any_of(challenger.ray_mesh_layouts(), [](auto const& mesh) { return mesh.triangles != 0; }));
    auto const recovered = device.gpu_memory_snapshot();
    RecordProperty("queued_backing_bytes", std::to_string(live.backing_bytes));
    RecordProperty("retiring_streaming_bytes", std::to_string(retiring.streaming.pending_retirement_bytes));
    RecordProperty("recovered_backing_bytes", std::to_string(recovered.backing_bytes));
    RecordProperty("peak_backing_bytes", std::to_string(recovered.residency.peak_backing_bytes));
    EXPECT_GT(recovered.subsystem(MemorySubsystem::RayTracing).allocated_bytes,
              live.subsystem(MemorySubsystem::RayTracing).allocated_bytes);
    EXPECT_GT(recovered.subsystem(MemorySubsystem::Shadows).allocated_bytes, live.subsystem(MemorySubsystem::Shadows).allocated_bytes);
    EXPECT_GE(recovered.residency.peak_backing_bytes, std::max(live.backing_bytes, recovered.backing_bytes));
}

TEST(RendererMeshLodGpu, IndexedPagesRetireBehindTheQueuedFrame) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(129, 97);
    auto world = test::world();
    world.camera.position = {0, 0, -25};
    auto row = test::section(7);
    row.mesh = grid();
    row.material.double_sided = true;
    world.sections = {row};
    row.bounds = test::bounds(row);
    world.sections.front().bounds = world.bounds = row.bounds;
    FrameOptions frame{.technique = Technique::Off, .output = Output::SurfaceId};
    frame.mesh_page_budget_kib = 14;
    frame.static_mesh_lod_error_pixels = .000001F;
    static_cast<void>(viewer.set_interactive_world(world, frame));
    auto const staged = viewer.mesh_lods().paging;
    ASSERT_GT(staged.uploads, 0U);
    ASSERT_GT(staged.staging_bytes, 0U);
    viewer.prepare(world.camera, frame);
    viewer.draw(world.camera, frame);
    auto const reference = viewer.capture_surface_ids().pixels;
    auto const before = viewer.mesh_lods().paging;
    EXPECT_EQ(before.loads, 1U);
    EXPECT_EQ(before.staging_bytes, staged.staging_bytes);
    EXPECT_EQ(viewer.mesh_page_uploads().size(), staged.uploads);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.mesh_lods().paging.loads, 0U);
    EXPECT_EQ(viewer.mesh_lods().paging.staging_bytes, 0U);
    EXPECT_TRUE(viewer.mesh_page_uploads().empty());
    ASSERT_EQ(before.resident, 1U);
    ASSERT_GT(before.committed_bytes, 0U);
    device.wait_idle();
    auto const memory = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::MeshPages); };
    auto const baseline = memory();
    test::run_with_gpu_held(device, [&] {
        viewer.draw(world.camera, frame, FrameExecution::Queued);
        auto const queued = device.last_submission();
        frame.mesh_page_budget_kib = 1;
        viewer.prepare(world.camera, frame);
        EXPECT_EQ(viewer.mesh_lods().paging.uploads, 0U);
        EXPECT_LT(viewer.mesh_lods().paging.committed_bytes, before.committed_bytes);
        EXPECT_GT(memory().pending_retirement_bytes, baseline.pending_retirement_bytes);
        frame.mesh_page_budget_kib = 14;
        viewer.prepare(world.camera, frame);
        EXPECT_EQ(viewer.mesh_lods().paging.uploads, 1U);
        EXPECT_GT(memory().allocated_bytes, baseline.allocated_bytes);
        EXPECT_FALSE(device.submission_complete(queued));
    });
    // Both prepares changed the scene revision after the queued draw.
    EXPECT_THROW(static_cast<void>(viewer.capture_surface_ids()), std::logic_error);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_surface_ids().pixels, reference);
    for (unsigned i = 0; i < 6; ++i) {
        frame.mesh_page_budget_kib = i % 2 ? 14 : 1;
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.mesh_lods().paging.uploads, i % 2);
        EXPECT_LE(viewer.mesh_lods().paging.committed_bytes, before.committed_bytes);
        EXPECT_EQ(viewer.capture_surface_ids().pixels, reference);
    }
    device.wait_idle();
    EXPECT_EQ(memory().pending_retirement_bytes, baseline.pending_retirement_bytes);
    EXPECT_EQ(memory().allocated_bytes, baseline.allocated_bytes);
}

TEST(RendererMeshLodGpu, CpuRayAtlasKeepsOnlySelectedDetailPages) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = test::world();
    world.sections = {test::section(7)};
    world.sections.front().mesh = grid();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 18;
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    frame.ray_build.gpu_binary = false;
    frame.static_mesh_lod_error_pixels = .000001F;
    Renderer viewer(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
    viewer.resize(128, 128);
    test::publish(viewer, world, true);
    frame.mesh_page_budget_kib = 1;
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().paging.resident, 0U);
    ASSERT_EQ(viewer.ray_mesh_layouts().size(), 1U);
    auto const hit = viewer.trace_shadow_segment({.1F, .05F, -3.F}, {.1F, .05F, 3.F});
    EXPECT_EQ(hit.status, ShadowSegmentStatus::Blocked);
    EXPECT_EQ(hit.entity, 7U);
    frame.match_camera_geometry = true;
    frame.recover_mesh_detail = false; // Measure the selected page atlas even with source streams retained.
    for (unsigned budget : {1U, 1024U, 1U}) {
        frame.mesh_page_budget_kib = budget;
        viewer.draw(world.camera, frame);
        auto const layouts = viewer.ray_mesh_layouts();
        ASSERT_GT(layouts.size(), 1U);
        EXPECT_EQ(viewer.mesh_lods().paging.resident == 0U, budget == 1U);
        for (auto const& row : layouts) {
            ASSERT_EQ(row.placements, 1U);
            ASSERT_EQ(row.owners.size(), 1U);
            EXPECT_FALSE(row.gpu_built);
            EXPECT_EQ(row.entity, 7U);
        }
    }
}

TEST(RendererMeshLodGpu, PageSwapPreservesMotionMaterialAndOffscreenCoverage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(128, 128);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 18;
    world.camera.orthographic_height_m = 18;
    world.environment.strength = 0;
    auto& sun = world.lights.front().properties;
    sun.direction = {-20, 0, -4};
    sun.color = {1, 1, 1};
    sun.intensity = 30;
    sun.shadows = true;
    auto grid_row = test::section(7);
    grid_row.mesh = grid();
    grid_row.primitive = 12;
    grid_row.material.base_color = {1, .05F, .05F};
    grid_row.material.double_sided = true;
    auto wall = test::section(9);
    wall.casts_shadows = false;
    test::set_translation(wall, {20, 0, 4});
    test::set_scale(wall, {17, 17, .1F});
    world.sections = {grid_row, wall};
    test::publish(viewer, world, true);
    FrameOptions frame{.technique = Technique::Hard, .ambient_occlusion = false};
    frame.match_camera_geometry = true; // Exercise the same-cut comparison explicitly.
    frame.recover_mesh_detail = false;  // Require a mix of changed and retained pages.
    frame.capture_guides = true;
    frame.mesh_page_budget_kib = 1;
    frame.static_mesh_lod_error_pixels = .000001F;
    frame.gpu_frustum_culling = false;
    frame.gpu_shadow_culling = false;
    viewer.draw(world.camera, frame);
    auto const first = viewer.shadow_publication();
    auto const ids = viewer.capture_surface_ids().pixels;
    ASSERT_EQ(ids[64 * 128 + 64], 7U);
    frame.mesh_page_budget_kib = 14;
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().paging.resident, 1U);
    EXPECT_EQ(viewer.capture_surface_ids().pixels, ids);
    auto const motion = viewer.capture_linear(Output::MotionVectors);
    unsigned   valid = 0, replaced = 0;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == 7) {
            if (motion.pixels[4 * i + 3] == 0) {
                ++replaced;
            } else {
                ++valid;
                ASSERT_NEAR(motion.pixels[4 * i], 0.F, .0001F);
                ASSERT_NEAR(motion.pixels[4 * i + 1], 0.F, .0001F);
            }
        }
    }
    EXPECT_GT(valid, 0U);
    EXPECT_GT(replaced, 0U);
    auto const         direct = viewer.capture_linear();
    constexpr unsigned center = (64 * 128 + 64) * 4;
    EXPECT_GT(direct.pixels[center], direct.pixels[center + 1]);
    frame.gpu_frustum_culling = frame.gpu_shadow_culling = true;
    frame.mesh_cluster_culling = true;
    viewer.draw(world.camera, frame);
    ASSERT_TRUE(viewer.frame_plan().effective.visibility_buffer());
    EXPECT_EQ(viewer.capture_surface_ids().pixels, ids);
    test::require_close_images(
        viewer.capture_linear(), direct, 3, [](float a, float b) { return .002F * std::max({1.F, std::abs(a), std::abs(b)}); },
        "Page swap indirect visibility");

    frame.mesh_page_budget_kib = 1024;
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().coarsened_sections, 0U);
    DirectX::XMFLOAT3 const begin{.13F, .07F, -1.F}, end{.13F, .07F, 1.F};
    EXPECT_EQ(viewer.trace_shadow_segment(begin, end, first).status, ShadowSegmentStatus::Stale);
    auto const exact = viewer.trace_shadow_segment(begin, end);
    ASSERT_EQ(exact.status, ShadowSegmentStatus::Blocked);
    EXPECT_EQ(exact.entity, 7U);
    EXPECT_EQ(exact.primitive, 12U);
    EXPECT_EQ(exact.source_triangle, 2U * (16 * 32 + 16));

    frame.mesh_page_budget_kib = 0;
    frame.static_mesh_lod_error_pixels = 0;
    viewer.draw(world.camera, frame);
    ASSERT_GT(viewer.mesh_lods().cluster_instances, 0U);
    for (unsigned y : {1U, 15U, 30U}) {
        float const v = float(y) * .5F - 8.F + .07F;
        auto const  hit = viewer.trace_shadow_segment({.13F, v, -1.F}, {.13F, v, 1.F});
        ASSERT_EQ(hit.status, ShadowSegmentStatus::Blocked);
        EXPECT_EQ(hit.source_triangle, 2U * (y * 32 + 16));
    }
    frame.mesh_page_budget_kib = 1024;
    frame.static_mesh_lod_error_pixels = .000001F;
    world.camera.position.x = 20;
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.mesh_lods().paging.resident, 0U);
    auto const wall_ids = viewer.capture_surface_ids().pixels;
    EXPECT_EQ(wall_ids[center / 4], 9U);
    EXPECT_EQ(std::ranges::count(wall_ids, scene::EntityId{7}), 0);
    auto const shadowed = viewer.capture_linear().pixels[center];
    auto const proxy = viewer.trace_shadow_segment(begin, end);
    EXPECT_EQ(proxy.status, ShadowSegmentStatus::Incomplete);
    EXPECT_EQ(proxy.omission, ShadowOmission::CoarseGeometry);
    frame.technique = Technique::Off;
    viewer.draw(world.camera, frame);
    EXPECT_GT(viewer.capture_linear().pixels[center], shadowed + .01F);
    frame.output = Output::PathReference;
    viewer.prepare(world.camera, frame);
    EXPECT_FALSE(viewer.ray_build_pending());
    EXPECT_EQ(viewer.mesh_lods().paging.pages, 0U);
    auto const reference = viewer.trace_shadow_segment(begin, end);
    EXPECT_EQ(reference.status, ShadowSegmentStatus::Blocked);
    EXPECT_EQ(reference.source_triangle, exact.source_triangle);
}

TEST(RendererMeshLodGpu, SharedPageSwapKeepsEachMovingPlacement) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(256, 128);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 36;
    world.camera.orthographic_height_m = 18;
    world.environment.strength = 0;
    world.lights.front().properties.direction = {0, 0, -1};
    auto left = test::section(7);
    left.mesh = grid();
    left.primitive = 1;
    left.material.double_sided = true;
    left.material.base_color = {1, .05F, .05F};
    test::set_translation(left, {-9, 0, 0});
    auto right = left;
    right.id = 8;
    right.material.base_color = {.05F, 1, .05F};
    test::set_translation(right, {9, 0, 0});
    world.sections = {left, right};
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.capture_guides = true;
    frame.recover_mesh_detail = false; // Both moving placements must exercise a page swap.
    frame.mesh_page_budget_kib = 1;
    frame.static_mesh_lod_error_pixels = .000001F;
    static_cast<void>(test::publish(viewer, world, false));
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().paging.resident, 0U);

    constexpr float delta = 36.F * 4.F / 256.F;
    world.sections[0].transform._41 += delta;
    world.sections[1].transform._41 -= delta;
    frame.mesh_page_budget_kib = 14;
    frame.gpu_frustum_culling = true;
    static_cast<void>(test::publish(viewer, world, false));
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().paging.resident, 1U);
    ASSERT_TRUE(viewer.frame_plan().effective.visibility_buffer());
    auto const              ids = viewer.capture_surface_ids().pixels;
    auto const              motion = viewer.capture_linear(Output::MotionVectors);
    auto const              lit = viewer.capture_linear();
    std::array<unsigned, 2> valid{}, replaced{};
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (!ids[i]) {
            continue;
        }
        unsigned const side = i % 256 < 128 ? 0U : 1U;
        ASSERT_EQ(ids[i], 7U + side);
        if (!motion.pixels[4 * i + 3]) {
            ++replaced[side];
            continue;
        }
        ++valid[side];
        ASSERT_NEAR(motion.pixels[4 * i], (side ? delta : -delta) / 36.F, .0001F);
        ASSERT_NEAR(motion.pixels[4 * i + 1], 0.F, .0001F);
    }
    for (unsigned side : {0U, 1U}) {
        EXPECT_GT(valid[side], 0U);
        EXPECT_GT(replaced[side], 0U);
        unsigned const center = 4U * (64 * 256 + 64 + 128 * side);
        EXPECT_GT(lit.pixels[center + side], lit.pixels[center + 1U - side]);
    }
    frame.gpu_frustum_culling = false;
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_surface_ids().pixels, ids);
    test::require_close_images(
        viewer.capture_linear(), lit, 3, [](float a, float b) { return .002F * std::max({1.F, std::abs(a), std::abs(b)}); },
        "Shared placements after a page swap");
}

TEST(RendererMeshLodGpu, IndexedClustersPreserveIdentity) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(129, 97);
    auto world = test::world();
    world.camera.position = {0, 0, -3};
    auto row = test::section(12);
    row.mesh = grid();
    row.material.double_sided = true;
    world.sections = {row};
    static_cast<void>(test::publish(viewer, world, false));
    renderer::FrameOptions options;
    options.output = renderer::Output::SurfaceId;
    options.gpu_frustum_culling = false;
    viewer.draw(world.camera, options);
    auto const baseline = viewer.capture_surface_ids().pixels;
    require(std::ranges::find(baseline, 12U) != baseline.end(), "Missing grid coverage in direct draw.");
    options.gpu_frustum_culling = true;
    options.mesh_cluster_culling = true;
    options.wave_culling = false;
    viewer.draw(world.camera, options);
    EXPECT_TRUE(viewer.frame_plan().effective.mesh_cluster_culling);
    EXPECT_FALSE(viewer.frame_plan().effective.wave_culling);
    require(viewer.capture_surface_ids().pixels == baseline, "Cluster culling lost visible pixels or changed source identity.");
    auto const counts = viewer.capture_culling_counts();
    require(counts.size() > 1 && std::ranges::find(counts, 0U) != counts.end() && std::ranges::find(counts, 1U) != counts.end(),
            "The GPU must actually reject some clusters while retaining visible clusters.");
    options.wave_culling = true;
    viewer.draw(world.camera, options);
    EXPECT_TRUE(viewer.frame_plan().effective.mesh_cluster_culling);
    EXPECT_EQ(viewer.frame_plan().effective.wave_culling, device.capabilities().wave_operations);
    EXPECT_EQ(viewer.capture_culling_counts(), counts);
    EXPECT_EQ(viewer.capture_surface_ids().pixels, baseline);
    ASSERT_TRUE(viewer.frame_plan().effective.visibility_buffer());
    options.mesh_page_budget_kib = 1;
    viewer.draw(world.camera, options);
    require(viewer.mesh_lods().paging.pages > 0 && viewer.mesh_lods().paging.resident == 0 &&
                viewer.capture_surface_ids().pixels == baseline,
            "Mixed-resolution page boundaries must leave no visible holes.");
    device.wait_idle();
}
} // namespace
