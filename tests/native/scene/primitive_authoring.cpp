#include "tests/native/scene/scene_fixture.h"
#include "tests/support/environment.h"
#include "engine/assets/primitive_mesh.h"
#include "engine/scene/authoring.h"
#include "engine/assets/engine_content.h"
#include "engine/scene/render_world.h"
#include "engine/project/project_authoring_session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <span>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::assets;
using namespace tajs::scene;
using Point = DirectX::XMFLOAT3;

using tajs::test::require;

void rejects(auto&& operation, char const* message) {
    try {
        operation();
    } catch (std::exception const&) {
        return;
    }
    throw std::runtime_error(message);
}

Point subtract(Point a, Point b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Point cross(Point a, Point b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

void verify_geometry(PrimitiveKind kind, MeshAsset const& mesh) {
    auto const& descriptor = primitive_descriptor(kind);
    require(!mesh.vertices.empty() && !mesh.indices.empty() && mesh.indices.size() % 3U == 0U && mesh.texcoord_mask == 1U &&
                mesh.tangent_texcoord == 0U,
            "Every primitive must provide indexed triangles, UV0, and a matching tangent channel.");
    require(mesh.min.x == descriptor.minimum.x && mesh.min.y == descriptor.minimum.y && mesh.min.z == descriptor.minimum.z &&
                mesh.max.x == descriptor.maximum.x && mesh.max.y == descriptor.maximum.y && mesh.max.z == descriptor.maximum.z,
            "Primitive dimensions must match the documented meter-scale bounds.");
    for (auto const& vertex : mesh.vertices) {
        Point const tangent{vertex.tangent.x, vertex.tangent.y, vertex.tangent.z};
        require(std::isfinite(dot(vertex.position, vertex.position)) && std::isfinite(vertex.uv.x) && std::isfinite(vertex.uv.y) &&
                    std::abs(dot(vertex.normal, vertex.normal) - 1.F) < .00001F && std::abs(dot(tangent, tangent) - 1.F) < .00001F &&
                    std::abs(dot(vertex.normal, tangent)) < .00001F && std::abs(vertex.tangent.w) == 1.F,
                "Primitive normals and tangents must be finite, unit, orthogonal frames, including poles and seams.");
        require(vertex.position.x >= mesh.min.x - .00001F && vertex.position.x <= mesh.max.x + .00001F &&
                    vertex.position.y >= mesh.min.y - .00001F && vertex.position.y <= mesh.max.y + .00001F &&
                    vertex.position.z >= mesh.min.z - .00001F && vertex.position.z <= mesh.max.z + .00001F && vertex.uv.x >= 0.F &&
                    vertex.uv.x <= 1.F && vertex.uv.y >= 0.F && vertex.uv.y <= 1.F,
                "Primitive positions and UVs must remain inside their declared bounds.");
    }

    using PositionKey = std::array<long, 3U>;
    using Edge = std::array<PositionKey, 2U>;
    auto const key = [](Point p) -> PositionKey { return {std::lround(p.x * 1e6F), std::lround(p.y * 1e6F), std::lround(p.z * 1e6F)}; };
    std::map<Edge, unsigned> edges;
    for (std::size_t triangle = 0U; triangle < mesh.indices.size(); triangle += 3U) {
        auto const& a = mesh.vertices.at(mesh.indices[triangle]);
        auto const& b = mesh.vertices.at(mesh.indices[triangle + 1U]);
        auto const& c = mesh.vertices.at(mesh.indices[triangle + 2U]);
        Point const ab = subtract(b.position, a.position), ac = subtract(c.position, a.position);
        auto const  normal = cross(ab, ac);
        require(dot(normal, normal) > 1e-12F, "Primitive topology must not contain degenerate triangles at poles or cone tips.");
        if (!descriptor.legacy_winding) {
            Point const shading_normal{a.normal.x + b.normal.x + c.normal.x, a.normal.y + b.normal.y + c.normal.y,
                                       a.normal.z + b.normal.z + c.normal.z};
            require(dot(normal, shading_normal) > 0.F, "New primitive winding must agree with outward normals.");
        }
        float const du_b = b.uv.x - a.uv.x, dv_b = b.uv.y - a.uv.y;
        float const du_c = c.uv.x - a.uv.x, dv_c = c.uv.y - a.uv.y;
        float const determinant = du_b * dv_c - du_c * dv_b;
        require(std::abs(determinant) > 1e-8F, "Each primitive triangle must have a usable UV tangent frame.");
        Point const uv_tangent{(ab.x * dv_c - ac.x * dv_b) / determinant, (ab.y * dv_c - ac.y * dv_b) / determinant,
                               (ab.z * dv_c - ac.z * dv_b) / determinant};
        Point const uv_bitangent{(ac.x * du_b - ab.x * du_c) / determinant, (ac.y * du_b - ab.y * du_c) / determinant,
                                 (ac.z * du_b - ab.z * du_c) / determinant};
        for (auto const* vertex : {&a, &b, &c}) {
            Point const tangent{vertex->tangent.x, vertex->tangent.y, vertex->tangent.z};
            require(dot(tangent, uv_tangent) > 0.F && dot(cross(vertex->normal, tangent), uv_bitangent) * vertex->tangent.w > 0.F,
                    "Authored tangent directions and handedness must follow UV derivatives.");
        }
        std::array const points{key(a.position), key(b.position), key(c.position)};
        for (std::size_t side = 0U; side < points.size(); ++side) {
            Edge edge{points[side], points[(side + 1U) % points.size()]};
            std::ranges::sort(edge);
            ++edges[edge];
        }
    }
    unsigned boundary_edges = 0U;
    for (auto const& [edge, count] : edges) {
        static_cast<void>(edge);
        require(count == 2U || (kind == PrimitiveKind::Plane && count == 1U),
                "Closed primitives must be watertight even across split UV and normal seams.");
        boundary_edges += count == 1U ? 1U : 0U;
    }
    require(boundary_edges == (kind == PrimitiveKind::Plane ? 4U : 0U), "Only the plane has four open boundary edges.");
}

void geometry_and_stable_assets() {
    AssetDatabase database;
    for (auto const& descriptor : primitive_descriptors) {
        auto const geometry = primitive_mesh(descriptor.kind);
        require(primitive_mesh(descriptor.kind) == geometry, "Immutable built-in geometry must be cached between placements.");
        verify_geometry(descriptor.kind, *geometry);
        auto const asset = engine_primitive_id(descriptor.kind);
        require(database.find(asset)->get<StaticMeshAsset>()->primitives.front().mesh == geometry,
                "Engine identity must resolve to cached geometry.");
        rejects([&] { database.rename(asset, "Renamed"); }, "Engine mesh must be read-only.");
        rejects([&] { database.move(asset, "Workshop/Geometry"); }, "Engine mesh cannot move.");
    }
    require(database.records().empty(), "Built-ins must not be stored in a project.");
    auto const material = engine_material_id;
    auto const neutral = database.resolve_material(material);
    require(neutral.base_color.x == .5F && neutral.base_color.y == .5F && neutral.base_color.z == .5F && neutral.roughness == .5F &&
                neutral.metallic == 0.F && neutral.opacity == 1.F,
            "A new default surface must be an explicit neutral opaque dielectric.");
    rejects([&] { database.set_material_parameter(material, "roughness", ".27"); }, "Engine material must be read-only.");
    rejects([&] { database.erase(material); }, "Cannot erase engine material.");
    auto const copy = database.duplicate(material, "Workshop neutral");
    database.move(copy, "Workshop/Finishes");
    database.set_material_parameter(copy, "roughness", ".27");
    require(database.resolve_material(material).roughness == .5F && database.resolve_material(copy).roughness == .27F,
            "Only the duplicated material changes.");
    auto const legacy = AssetId{0xbd12e3b07345561bULL, 0xaac2f6871ca274cfULL};
    database.create_with_id(legacy, "Legacy surface", MaterialAsset{});
    database.set_material_parameter(legacy, "roughness", ".42");
    require(database.resolve_material(legacy).roughness == .42F, "Existing project-owned defaults must remain editable.");
    AssetDatabase collisions;
    rejects([&] { collisions.create_with_id(engine_primitive_id(PrimitiveKind::Sphere), "Occupied sphere ID", MaterialAsset{}); },
            "Project assets cannot shadow Engine Content.");
    rejects([&] { collisions.create("Broken", MaterialInstanceAsset{.parent = {engine_content_namespace, 9999}}); },
            "Unknown engine revisions must fail dependency validation.");
    require(collisions.records().empty(), "Rejected writes must preserve the project catalog.");
    rejects([&] { collisions.create_with_id({}, "Empty identity", MaterialAsset{}); }, "Explicit asset creation must reject an empty ID.");
}

void history_material_assignment_and_reopen(std::filesystem::path const& root) {
    auto const directory = std::filesystem::absolute(root) / asset_id_string(new_asset_id());
    auto const path = directory / "Primitives.tproject";
    create_native_project(path, "Primitive authoring");
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(path));
    auto const                                      level = session.open_scene(session.project()->startup_scene());
    auto                                            document = *session.find_scene(level)->document;
    auto                                            catalog = std::make_shared<AssetDatabase>(*session.database());
    auto const                                      initial_entities = document.size(), initial_assets = catalog->records().size();
    std::vector<std::pair<PrimitiveKind, EntityId>> entities;
    for (auto const& descriptor : entity_template_descriptors) {
        if (descriptor.primitive) {
            auto const entity = create_entity(document, *catalog, descriptor.kind,
                                              {static_cast<float>(entities.size()) * 2.F, descriptor.ground_clearance_m, 0.F});
            entities.emplace_back(*descriptor.primitive, entity);
        }
    }
    session.commit({.scene = level, .document = std::move(document), .database = std::move(catalog)});
    session.restore(HistoryDirection::Undo);
    require(session.find_scene(level)->document->size() == initial_entities && session.database()->records().size() == initial_assets,
            "Undo must remove primitive entities and newly created dependencies in the same transaction.");
    session.restore(HistoryDirection::Redo);
    require(session.find_scene(level)->document->size() == initial_entities + entities.size(),
            "Redo must restore all primitive entities with their stable identities.");

    document = *session.find_scene(level)->document;
    catalog = std::make_shared<AssetDatabase>(*session.database());
    auto const sphere = std::ranges::find(entities, PrimitiveKind::Sphere, &std::pair<PrimitiveKind, EntityId>::first)->second;
    auto const accent = catalog->create("Accent", MaterialInstanceAsset{.parent = engine_material_id}, "Materials");
    catalog->set_material_parameter(accent, "roughness", ".14");
    catalog->set_material_parameter(accent, "metallic", ".8");
    set_material_slot(document, sphere, "surface", accent);
    auto const project_mesh = catalog->duplicate(engine_primitive_id(PrimitiveKind::Box), "Project box");
    catalog->move(project_mesh, "Workshop/Geometry");
    session.commit({.scene = level, .document = std::move(document), .database = std::move(catalog)});
    auto const published = extract_render_world(*session.find_scene(level)->document, *session.database());
    auto const section = std::ranges::find(published.sections, sphere, &EvaluatedStaticMeshSection::id);
    require(section != published.sections.end() && section->material.roughness == .14F && section->material.metallic == .8F,
            "A primitive's assigned Material Instance must reach render-world publication.");
    session.save({DocumentKind::Scene, level});
    require(!session.project()->asset_store().find(project_mesh) && session.dirty({DocumentKind::Asset, project_mesh}),
            "Saving one Level must not publish the unrelated explicit mesh copy.");
    session.save({DocumentKind::Asset, project_mesh});

    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(path));
    auto const    loaded = reopened.open_scene(reopened.project()->startup_scene());
    auto const&   world = *reopened.find_scene(loaded)->document;
    AssetDatabase reused = *reopened.database();
    auto const    saved_count = reused.records().size();
    for (auto const& [kind, entity] : entities) {
        auto const mesh = world.get<StaticMeshComponent>(entity).mesh;
        require(mesh == engine_primitive_id(kind), "Native save/reopen must retain engine mesh identities.");
        verify_geometry(kind, *reused.find(mesh)->get<StaticMeshAsset>()->primitives.front().mesh);
    }
    require(saved_count == initial_assets + 2 && reused.find(project_mesh)->folder == std::filesystem::path("Workshop/Geometry"),
            "Only the explicit mesh copy and material instance belong to the project.");
    auto const closure = reopened.project()->asset_store().load_closure(std::array{accent, engine_primitive_id(PrimitiveKind::Box)});
    require(closure.size() == 1 && closure.front().id == accent, "Disk closure should load only project assets.");
    auto const restored = extract_render_world(world, reused);
    auto const material = std::ranges::find(restored.sections, sphere, &EvaluatedStaticMeshSection::id);
    require(material != restored.sections.end() && material->material.roughness == .14F && material->material.metallic == .8F,
            "The entity's assigned Material Instance and inherited default must survive saving and reopening.");
}
TEST(ScenePrimitiveAuthoring, StandaloneLevelResolvesEngineDependencies) {
    test::TestDirectory temp;
    AssetDatabase       assets;
    auto                level = create_default_scene();
    auto const          box = create_entity(level, assets, EntityTemplate::Box, {});
    auto const          file = temp.path() / "Standalone.tscene";
    std::ofstream(file, std::ios::binary) << tajs::test::scene_bytes(new_asset_id(), "Standalone", level);
    auto const opened = open_scene(file);
    auto const id = opened.document.get<StaticMeshComponent>(box).mesh;
    EXPECT_EQ(id, engine_primitive_id(PrimitiveKind::Box));
    EXPECT_EQ(opened.assets.find(id), engine_asset(id));
    EXPECT_EQ(extract_render_world(opened.document, opened.assets).sections.size(), 1U);
}
} // namespace

TEST(ScenePrimitiveAuthoring, GeometryAndStableAssets) { geometry_and_stable_assets(); }

TEST(ScenePrimitiveAuthoring, HistoryMaterialAssignmentAndReopen) {
    tajs::test::TestDirectory temp;
    history_material_assignment_and_reopen(temp.path());
}
