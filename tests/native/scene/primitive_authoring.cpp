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
#include <cstring>
#include <set>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <numbers>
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

// Integrate regular polygon cross sections independently of triangle order.
// The radius varies linearly between latitude samples on the faceted surface.
struct Measures {
    double   area = 0, volume = 0;
    unsigned triangles = 0;
};
Measures expected_measures(PrimitiveKind kind) {
    using enum PrimitiveKind;
    constexpr double pi = std::numbers::pi;
    if (kind == Box)
        return {6, 1, 12};
    if (kind == Plane)
        return {1, 0, 2};
    unsigned const n = kind == Column ? 24 : 32;
    double const   s = std::sin(pi / n), c = std::cos(pi / n);
    double const   disk = n * s * c;
    if (kind == Cone)
        return {.25 * disk + .5 * n * s * std::hypot(1., .5 * c), disk / 12, 2 * n};
    if (kind == Cylinder || kind == Column) {
        double r = kind == Column ? 1 : .5;
        return {2 * r * (disk * r + n * s), disk * r * r, 4 * n};
    }
    if (kind != Sphere && kind != Capsule)
        throw std::logic_error("Missing primitive surface reference.");
    Measures result;
    for (unsigned i = 0; i < 8; ++i) {
        double a = i * pi / 16, b = (i + 1) * pi / 16;
        double r = .5 * std::sin(a), R = .5 * std::sin(b), h = .5 * (std::cos(a) - std::cos(b));
        result.area += 2 * n * s * (r + R) * std::hypot(h, c * (R - r));
        result.volume += 2 * disk * h * (r * r + r * R + R * R) / 3;
        result.triangles += 2 * n * (i ? 2 : 1);
    }
    if (kind == Capsule) {
        result.area += n * s;
        result.volume += .25 * disk;
        result.triangles += 2 * n;
    }
    return result;
}

TEST(ScenePrimitiveAuthoring, FacetedAreaAndSignedVolume) {
    for (auto const& descriptor : primitive_descriptors) {
        SCOPED_TRACE(std::string(descriptor.label));
        auto mesh = primitive_mesh(descriptor.kind);
        auto expected = expected_measures(descriptor.kind);
        ASSERT_EQ(mesh->indices.size(), 3U * expected.triangles);
        double   area = 0, volume = 0;
        unsigned reversed = 0;
        for (std::size_t i = 0; i < mesh->indices.size(); i += 3) {
            auto vertex = [&](unsigned j) -> MeshVertex const& { return mesh->vertices.at(mesh->indices[i + j]); };
            auto a = vertex(0).position, b = vertex(1).position, c = vertex(2).position;
            auto normal = cross(subtract(b, a), subtract(c, a));
            area += .5 * std::sqrt(double(dot(normal, normal)));
            volume += dot(a, normal) / 6.;
            if (dot(normal, vertex(0).normal) <= 0 || dot(normal, vertex(1).normal) <= 0 || dot(normal, vertex(2).normal) <= 0)
                ++reversed;
        }
        EXPECT_EQ(reversed, 0U);
        EXPECT_NEAR(area, expected.area, 2e-6);
        EXPECT_NEAR(volume, expected.volume, 2e-6);
    }
}

// Test the analytic surfaces independently of the generator's ring and quad helpers.
void check_surface(PrimitiveKind kind, MeshVertex const& v) {
    using enum PrimitiveKind;
    constexpr double pi = std::numbers::pi;
    auto const       p = v.position, n = v.normal;
    auto const       u = v.uv.x, t = v.uv.y;
    auto             close = [](double a, double b) { EXPECT_NEAR(a, b, 2e-6); };
    EXPECT_EQ(v.uv1.x, 0.F);
    EXPECT_EQ(v.uv1.y, 0.F);
    for (auto channel : {v.color.x, v.color.y, v.color.z, v.color.w})
        EXPECT_EQ(channel, 1.F);
    if (kind == Box || kind == Plane) {
        if (kind == Plane)
            EXPECT_EQ(n.y, 1.F);
        else {
            for (float x : {p.x, p.y, p.z})
                EXPECT_EQ(std::abs(x), .5F);
            EXPECT_EQ(std::abs(n.x) + std::abs(n.y) + std::abs(n.z), 1.F);
        }
        close(dot(n, p), kind == Box ? .5 : 0.);
        Point const tangent{v.tangent.x, v.tangent.y, v.tangent.z};
        close(dot(p, tangent), u - .5);
        close(dot(p, cross(n, tangent)) * v.tangent.w, t - .5);
        return;
    }
    bool const   rounded = kind == Sphere || kind == Capsule;
    double const radius = kind == Column ? 1. : .5;
    if (!rounded && std::abs(n.y) == 1.F) {
        close(p.y, kind == Column ? (n.y + 1) * .5 : n.y * .5);
        if (kind == Cone)
            EXPECT_EQ(n.y, -1.F);
        close(std::hypot(p.x, p.z), p.x == 0 && p.z == 0 ? 0 : radius);
        close(u, .5 + p.x / (2 * radius));
        close(t, .5 + p.z / (2 * radius));
        return;
    }
    double const x = std::cos(2 * pi * u), z = std::sin(2 * pi * u);
    close(v.tangent.x, -z);
    close(v.tangent.y, 0);
    close(v.tangent.z, x);
    EXPECT_EQ(v.tangent.w, 1.F);
    double const r = std::hypot(double(p.x), double(p.z));
    close(p.x, r * x);
    close(p.z, r * z);
    if (rounded) {
        double const axis = kind == Sphere ? 0. : std::clamp(double(p.y), -.5, .5);
        close(std::hypot(r, p.y - axis), radius);
        close(n.x, p.x / radius);
        close(n.y, (p.y - axis) / radius);
        close(n.z, p.z / radius);
        double const arc = radius * std::atan2(r, p.y - axis);
        close(t, kind == Sphere ? arc / (pi * radius) : (arc + .5 - axis) / (pi * radius + 1));
    } else {
        close(t, (kind == Column ? 1. : .5) - p.y);
        close(r, kind == Cone ? radius * t : radius);
        double const slope = kind == Cone ? .5 : 0.;
        double const length = std::hypot(1., slope);
        close(n.x, x / length);
        close(n.y, slope / length);
        close(n.z, z / length);
    }
}

TEST(ScenePrimitiveAuthoring, AnalyticSurfacesAndIndexedAttributes) {
    for (auto const& descriptor : primitive_descriptors) {
        SCOPED_TRACE(std::string(descriptor.label));
        auto mesh = primitive_mesh(descriptor.kind);
        auto corners = primitive_vertices(descriptor.kind);
        ASSERT_EQ(mesh->topology, MeshTopology::Triangles);
        ASSERT_EQ(corners.size(), mesh->indices.size());
        std::vector<bool> used(mesh->vertices.size());
        for (std::size_t i = 0; i < corners.size(); ++i) {
            auto index = mesh->indices[i];
            ASSERT_LT(index, used.size());
            used[index] = true;
            EXPECT_EQ(std::memcmp(&corners[i], &mesh->vertices[index], sizeof(MeshVertex)), 0) << i;
        }
        EXPECT_EQ(std::ranges::count(used, false), 0);
        for (std::size_t i = 0; i < mesh->vertices.size(); ++i) {
            SCOPED_TRACE(i);
            check_surface(descriptor.kind, mesh->vertices[i]);
        }
        for (auto axis : {&Point::x, &Point::y, &Point::z}) {
            auto bounds = std::ranges::minmax_element(mesh->vertices, {}, [axis](auto const& v) { return v.position.*axis; });
            EXPECT_EQ(bounds.min->position.*axis, mesh->min.*axis);
            EXPECT_EQ(bounds.max->position.*axis, mesh->max.*axis);
        }
    }
}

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

    using PositionKey = std::array<float, 3U>;
    using Edge = std::array<PositionKey, 2U>;
    auto const key = [](Point p) -> PositionKey { return {p.x, p.y, p.z}; };
    // Collapse attribute seams by exact position. Every interior edge must
    // have opposite uses and every vertex must have a single incident fan.
    std::map<Edge, unsigned>                                  edges;
    std::map<PositionKey, std::map<PositionKey, PositionKey>> links;
    std::set<std::array<PositionKey, 3>>                      faces;
    for (std::size_t triangle = 0U; triangle < mesh.indices.size(); triangle += 3U) {
        auto const& a = mesh.vertices.at(mesh.indices[triangle]);
        auto const& b = mesh.vertices.at(mesh.indices[triangle + 1U]);
        auto const& c = mesh.vertices.at(mesh.indices[triangle + 2U]);
        Point const ab = subtract(b.position, a.position), ac = subtract(c.position, a.position);
        auto const  normal = cross(ab, ac);
        require(dot(normal, normal) > 1e-12F, "Primitive topology must not contain degenerate triangles at poles or cone tips.");
        {
            Point const shading_normal{a.normal.x + b.normal.x + c.normal.x, a.normal.y + b.normal.y + c.normal.y,
                                       a.normal.z + b.normal.z + c.normal.z};
            require(dot(normal, shading_normal) > 0.F, "Primitive winding must agree with outward normals.");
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
        auto             face = points;
        std::ranges::sort(face);
        require(faces.insert(face).second, "Duplicate primitive triangle.");
        for (std::size_t side = 0U; side < points.size(); ++side) {
            require(links[points[side]].emplace(points[(side + 1) % 3], points[(side + 2) % 3]).second,
                    "Adjacent faces must traverse their common edge in opposite directions.");
            Edge edge{points[side], points[(side + 1U) % points.size()]};
            std::ranges::sort(edge);
            ++edges[edge];
        }
    }
    bool const plane = kind == PrimitiveKind::Plane;
    require(links.size() + faces.size() == edges.size() + (plane ? 1U : 2U), "Unexpected Euler characteristic.");
    std::set<PositionKey>    reached;
    std::vector<PositionKey> pending{links.begin()->first};
    while (!pending.empty()) {
        auto point = pending.back();
        pending.pop_back();
        if (!reached.insert(point).second)
            continue;
        for (auto const& edge : links.at(point))
            pending.push_back(edge.first);
    }
    require(reached.size() == links.size(), "Primitive contains disconnected components.");
    for (auto const& link : links) {
        auto const& fan = link.second;
        auto        start = fan.begin()->first;
        if (plane) {
            auto first = std::ranges::find_if(fan, [&](auto const& entry) {
                return std::ranges::none_of(fan, [&](auto const& next) { return next.second == entry.first; });
            });
            require(first != fan.end(), "Plane corner must have an open fan.");
            start = first->first;
        }
        auto current = start;
        for (std::size_t i = 0; i < fan.size(); ++i) {
            require(fan.contains(current) && (!i || current != start), "Disconnected vertex fan.");
            current = fan.at(current);
        }
        require(plane ? !fan.contains(current) : current == start, "Invalid fan boundary.");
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
