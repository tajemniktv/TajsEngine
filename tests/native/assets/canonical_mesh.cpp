#include "tests/support/environment.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/collision.h"
#include "engine/assets/mesh_pages.h"
#include "engine/assets/native_import.h"
#include "engine/assets/virtual_geometry_product.h"
#include "engine/core/document_json.h"
#include "engine/project/project_authoring.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <format>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace {
using namespace tajs;
using namespace tajs::assets;
using namespace tajs::scene;
using Path = std::filesystem::path;
using SourceIndex = std::uint32_t;
using Edge = std::pair<SourceIndex, SourceIndex>;

constexpr std::string_view square = "v 0 0 2\nv 1 0 2\nv 1 1 2\nv 0 1 2\n";
constexpr std::string_view normal = "vn 0 0 1\n";
constexpr std::array       native_square{std::array{0.F, 0.F, -2.F}, std::array{1.F, 0.F, -2.F}, std::array{1.F, 1.F, -2.F},
                                         std::array{0.F, 1.F, -2.F}};

void write_source(Path const& file, std::string_view contents) {
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.close();
    test::require(static_cast<bool>(output), "Could not write canonical OBJ fixture.");
}

StaticMeshAsset reopen_obj(Path const& root, std::string_view obj, std::string_view mtl = {}) {
    auto const source = root / "Source/Mesh.obj";
    auto const project_file = root / "Project/Geometry.tproject";
    std::filesystem::create_directories(source.parent_path());
    write_source(source, obj);
    if (!mtl.empty()) {
        write_source(source.parent_path() / "Mesh.mtl", mtl);
    }
    AssetId mesh_id;
    {
        create_native_project(project_file, "Canonical mesh test");
        NativeProject project(project_file);
        auto          revisions = project_asset_revisions(project);
        auto          database = project.asset_store().load_catalog();
        auto const    baseline = database;
        auto const    imported =
            apply_native_import(database, read_native_import(source, AssetKind::Scene), {.project_root = project_file.parent_path()});
        test::require(static_cast<bool>(imported.asset), "Could not import standalone OBJ.");
        auto const* mesh = database.find(source, "mesh:name:Mesh");
        test::require(mesh != nullptr, "Standalone import did not publish a native mesh.");
        mesh_id = mesh->id;
        write_project_changes(project, baseline, database, revisions);
    }
    std::filesystem::rename(source.parent_path(), root / "Source offline");
    test::require(!std::filesystem::exists(source), "Fixture OBJ must be unavailable during reopen.");
    NativeProject reopened(project_file);
    auto const    database = reopened.asset_store().load_catalog();
    auto const*   record = database.find(mesh_id);
    test::require(record != nullptr && record->get<StaticMeshAsset>() != nullptr, "Native project lost its imported OBJ mesh.");
    return *record->get<StaticMeshAsset>();
}

std::array<float, 2> xy(DirectX::XMFLOAT2 value) { return {value.x, value.y}; }
std::array<float, 3> xyz(DirectX::XMFLOAT3 value) { return {value.x, value.y, value.z}; }
std::array<float, 4> xyzw(DirectX::XMFLOAT4 value) { return {value.x, value.y, value.z, value.w}; }

SourceIndex source_point(CanonicalMesh const& mesh, std::size_t corner_index) {
    return mesh.points.at(mesh.corners.at(corner_index).point).source_point;
}

std::map<Edge, unsigned> authored_edges(CanonicalMesh const& mesh) {
    std::map<Edge, unsigned> edges;
    for (auto const& edge : build_mesh_edges(mesh)) {
        auto const a = mesh.points.at(edge.first_point).source_point;
        auto const b = mesh.points.at(edge.second_point).source_point;
        Edge const key{std::min(a, b), std::max(a, b)};
        EXPECT_TRUE(edges.emplace(key, static_cast<unsigned>(edge.uses.size())).second);
        for (auto const& use : edge.uses) {
            auto const& face = mesh.faces.at(use.face);
            EXPECT_GE(use.corner, face.first_corner);
            EXPECT_LT(use.corner, face.first_corner + face.corner_count);
            auto const next = face.first_corner + (use.corner - face.first_corner + 1) % face.corner_count;
            auto const from = source_point(mesh, use.corner);
            auto const to = source_point(mesh, next);
            EXPECT_EQ((Edge{std::min(from, to), std::max(from, to)}), key);
        }
    }
    return edges;
}

void expect_face(CanonicalMesh const& mesh, std::size_t index, std::initializer_list<SourceIndex> boundary) {
    auto const& face = mesh.faces.at(index);
    EXPECT_EQ(face.source_face, index);
    ASSERT_EQ(face.corner_count, boundary.size());
    auto corner = face.first_corner;
    for (auto const point : boundary) {
        EXPECT_EQ(source_point(mesh, corner++), point);
    }
}

std::array<SourceIndex, 3> triangle_points(CanonicalMesh const& mesh, std::size_t index) {
    auto const& c = mesh.triangles.at(index).corners;
    return {source_point(mesh, c[0]), source_point(mesh, c[1]), source_point(mesh, c[2])};
}

void expect_rebuilt_section(StaticMeshAsset const& asset, std::size_t section_index) {
    SCOPED_TRACE(section_index);
    auto const& canonical = *asset.canonical;
    auto const& section = canonical.sections.at(section_index);
    auto const  rebuilt = build_mesh_section(canonical, section_index);
    auto const  resident = asset.primitives.at(section_index).mesh;
    ASSERT_TRUE(resident);
    EXPECT_EQ(rebuilt.indices, resident->indices);
    EXPECT_EQ(rebuilt.vertices.size(), resident->vertices.size());
    EXPECT_EQ(rebuilt.texcoord_mask, resident->texcoord_mask);
    EXPECT_EQ(rebuilt.tangent_texcoord, resident->tangent_texcoord);
    EXPECT_EQ(xyz(rebuilt.min), xyz(resident->min));
    EXPECT_EQ(xyz(rebuilt.max), xyz(resident->max));
    ASSERT_EQ(rebuilt.indices.size(), section.triangle_count * 3U);
    for (std::size_t i = 0; i < section.triangle_count; ++i) {
        auto const& triangle = canonical.triangles.at(section.first_triangle + i);
        auto const& face = canonical.faces.at(triangle.face);
        EXPECT_EQ(face.section, section_index);
        for (std::size_t j = 0; j < triangle.corners.size(); ++j) {
            auto const corner_index = triangle.corners[j];
            EXPECT_GE(corner_index, face.first_corner);
            EXPECT_LT(corner_index, face.first_corner + face.corner_count);
            auto const& corner = canonical.corners.at(corner_index);
            auto const& vertex = rebuilt.vertices.at(rebuilt.indices.at(i * 3 + j));
            EXPECT_EQ(xyz(vertex.position), xyz(canonical.points.at(corner.point).position));
            EXPECT_EQ(xyz(vertex.normal), xyz(corner.normal));
            EXPECT_EQ(xy(vertex.uv), xy(corner.uv));
            EXPECT_EQ(xy(vertex.uv1), xy(corner.uv1));
            auto const& saved = resident->vertices.at(resident->indices.at(i * 3 + j));
            EXPECT_EQ(xyz(vertex.position), xyz(saved.position));
            EXPECT_EQ(xyz(vertex.normal), xyz(saved.normal));
            EXPECT_EQ(xy(vertex.uv), xy(saved.uv));
            EXPECT_EQ(xyzw(vertex.tangent), xyzw(saved.tangent));
            EXPECT_EQ(xy(vertex.uv1), xy(saved.uv1));
        }
    }
}
} // namespace

TEST(AssetsCanonicalMesh, ObjPolygonAndAuthoredTrianglesKeepDistinctBoundaries) {
    test::TestDirectory temp;
    auto const          obj = std::string(square) + std::string(normal);
    auto const          quad = reopen_obj(temp.path() / "quad", obj + "f 1//1 2//1 3//1 4//1\n");
    auto const          triangles = reopen_obj(temp.path() / "triangles", obj + "f 4//1 1//1 2//1\nf 2//1 3//1 4//1\n");
    auto const          alternate = reopen_obj(temp.path() / "alternate", obj + "f 1//1 2//1 3//1\nf 1//1 3//1 4//1\n");
    ASSERT_TRUE(quad.canonical);
    ASSERT_TRUE(triangles.canonical);
    ASSERT_TRUE(alternate.canonical);
    auto const& polygon = *quad.canonical;
    auto const& authored = *triangles.canonical;
    auto const& other_diagonal = *alternate.canonical;
    ASSERT_EQ(polygon.points.size(), 4U);
    ASSERT_EQ(polygon.faces.size(), 1U);
    ASSERT_EQ(polygon.corners.size(), 4U);
    ASSERT_EQ(polygon.triangles.size(), 2U);
    EXPECT_EQ(canonical_triangle(polygon, 0, 0).face, 0U);
    EXPECT_EQ(canonical_triangle(polygon, 0, 1).face, 0U);
    EXPECT_EQ(canonical_triangle(authored, 0, 1).face, 1U);
    expect_face(polygon, 0, {0, 1, 2, 3});
    std::map<Edge, unsigned> const boundary{{{0, 1}, 1}, {{0, 3}, 1}, {{1, 2}, 1}, {{2, 3}, 1}};
    EXPECT_EQ(authored_edges(polygon), boundary);
    for (auto const& point : polygon.points) {
        EXPECT_EQ(xyz(point.position), native_square.at(point.source_point));
    }
    ASSERT_EQ(authored.points.size(), 4U);
    ASSERT_EQ(authored.faces.size(), 2U);
    ASSERT_EQ(authored.corners.size(), 6U);
    ASSERT_EQ(authored.triangles.size(), 2U);
    expect_face(authored, 0, {3, 0, 1});
    expect_face(authored, 1, {1, 2, 3});
    auto with_diagonal = boundary;
    with_diagonal[{1, 3}] = 2;
    EXPECT_EQ(authored_edges(authored), with_diagonal);
    with_diagonal = boundary;
    with_diagonal[{0, 2}] = 2;
    EXPECT_EQ(authored_edges(other_diagonal), with_diagonal);

    // The native product reverses the input winding when reflecting Z.
    constexpr std::array first{3U, 1U, 0U};
    constexpr std::array second{1U, 3U, 2U};
    EXPECT_EQ(triangle_points(authored, 0), first);
    EXPECT_EQ(triangle_points(authored, 1), second);
    EXPECT_EQ(authored.triangles[0].face, 0U);
    EXPECT_EQ(authored.triangles[1].face, 1U);
    EXPECT_EQ(polygon.triangles[0].face, 0U);
    EXPECT_EQ(polygon.triangles[1].face, 0U);
    std::array<unsigned, 2> triangle_masks{};
    for (std::size_t i = 0; i < polygon.triangles.size(); ++i) {
        auto const indices = triangle_points(polygon, i);
        auto const a = native_square.at(indices[0]);
        auto const b = native_square.at(indices[1]);
        auto const c = native_square.at(indices[2]);
        EXPECT_EQ((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]), -1.F);
        triangle_masks[i] = (1U << indices[0]) | (1U << indices[1]) | (1U << indices[2]);
    }
    // Either diagonal can cover the square. Both triangles must share its opposite endpoints.
    EXPECT_EQ(triangle_masks[0] | triangle_masks[1], 0b1111U);
    auto const diagonal = triangle_masks[0] & triangle_masks[1];
    EXPECT_TRUE(diagonal == 0b0101U || diagonal == 0b1010U);
    expect_rebuilt_section(quad, 0);
    expect_rebuilt_section(triangles, 0);
    expect_rebuilt_section(alternate, 0);
}

TEST(AssetsCanonicalMesh, ObjUvSeamPreservesConnectivityAndCoincidentPoints) {
    test::TestDirectory temp;
    std::string const   uvs = "vt 0 1\nvt 0 0\nvt 1 0\nvt 0.75 0.25\nvt 1 1\nvt 0.25 0.75\n";
    auto const          start = std::string(square);
    auto const          attributes = std::string(normal) + uvs;
    auto const connected = reopen_obj(temp.path() / "connected", start + attributes + "f 4/1/1 1/2/1 2/3/1\nf 2/4/1 3/5/1 4/6/1\n");
    auto const loose_faces = "f 4/1/1 1/2/1 2/3/1\nf 6/4/1 3/5/1 5/6/1\n";
    auto const disconnected = reopen_obj(temp.path() / "disconnected", start + "v 0 1 2\nv 1 0 2\n" + attributes + loose_faces);
    auto const moved = reopen_obj(temp.path() / "moved", start + "v -0.25 1 2\nv 1 0 2\n" + attributes + loose_faces);
    ASSERT_TRUE(connected.canonical);
    ASSERT_TRUE(disconnected.canonical);
    ASSERT_TRUE(moved.canonical);
    auto const& shared = *connected.canonical;
    auto const& loose = *disconnected.canonical;
    EXPECT_EQ(shared.points.size(), 4U);
    EXPECT_EQ(loose.points.size(), 6U);
    expect_face(shared, 0, {3, 0, 1});
    expect_face(shared, 1, {1, 2, 3});
    expect_face(loose, 0, {3, 0, 1});
    expect_face(loose, 1, {5, 2, 4});
    auto const shared_edges = authored_edges(shared);
    auto const disconnected_edges = authored_edges(loose);
    EXPECT_EQ(shared_edges.size(), 5U);
    EXPECT_EQ(shared_edges.at({1, 3}), 2U);
    EXPECT_EQ(disconnected_edges.size(), 6U);
    EXPECT_TRUE(std::ranges::all_of(disconnected_edges, [](auto const& edge) { return edge.second == 1; }));
    for (auto const* mesh : {&shared, &loose}) {
        auto const& before = mesh->corners.at(mesh->faces[0].first_corner + 2);
        auto const& after = mesh->corners.at(mesh->faces[1].first_corner);
        EXPECT_EQ(xyz(mesh->points.at(before.point).position), native_square[1]);
        EXPECT_EQ(xyz(mesh->points.at(after.point).position), native_square[1]);
        EXPECT_EQ(before.point == after.point, mesh == &shared);
        EXPECT_EQ(before.source_uv, 2U);
        EXPECT_EQ(after.source_uv, 3U);
        EXPECT_EQ(xy(before.source_uv_value), (std::array{1.F, 0.F}));
        EXPECT_EQ(xy(after.source_uv_value), (std::array{0.75F, 0.25F}));
        EXPECT_EQ(xy(before.uv), (std::array{1.F, 1.F}));
        EXPECT_EQ(xy(after.uv), (std::array{0.75F, 0.75F}));
    }
    auto const& moved_corner = moved.canonical->corners.at(moved.canonical->faces.at(1).first_corner + 2);
    EXPECT_EQ(xyz(moved.canonical->points.at(moved_corner.point).position), (std::array{-0.25F, 1.F, -2.F}));
    expect_rebuilt_section(connected, 0);
    expect_rebuilt_section(disconnected, 0);
    expect_rebuilt_section(moved, 0);
}

TEST(AssetsCanonicalMesh, IndexedDataCannotSilentlyReplaceTheImportedDefinition) {
    test::TestDirectory temp;
    auto const          source = temp.path() / "Mesh.obj";
    write_source(source, std::string(square) + "f 1 2 3 4\n");
    AssetDatabase database;
    apply_native_import(database, read_native_import(source, AssetKind::Scene), {.project_root = temp.path()});
    auto const* record = database.find(source, "mesh:name:Mesh");
    ASSERT_TRUE(record);
    ASSERT_TRUE(record->get<StaticMeshAsset>()->canonical);
    auto document = document_json::Json::parse(encode_native_asset(*record, {}));
    // Leave all indexed bytes and source metadata intact.
    ASSERT_EQ(document.at("payload").erase("canonical"), 1U);
    EXPECT_THROW(decode_native_asset(document.dump(), {}), std::invalid_argument);
    auto broken = *record;
    auto product = *record->get<StaticMeshAsset>();
    product.canonical.reset();
    broken.payload = std::make_shared<AssetPayload>(std::move(product));
    EXPECT_THROW(encode_native_asset(broken, {}), std::invalid_argument);
}

TEST(AssetsCanonicalMesh, ReimportReplacesTopologyEvenWhenIndexedTrianglesMatch) {
    test::TestDirectory temp;
    auto const          source = temp.path() / "Mesh.obj";
    auto const          prefix = std::string(square) + std::string(normal);
    write_source(source, prefix + "f 1//1 2//1 3//1 4//1\n");
    AssetDatabase db;
    auto const    import = [&](AssetId existing) {
        return apply_native_import(db, read_native_import(source, AssetKind::Scene), {.project_root = temp.path(), .existing = existing});
    };
    auto const  first = import({});
    auto const* record = db.find(source, "mesh:name:Mesh");
    ASSERT_NE(record, nullptr);
    auto const id = record->id;
    auto       before = *record->get<StaticMeshAsset>();
    ASSERT_TRUE(before.canonical);
    before.weld_vertices = true;
    db.replace(id, before);
    auto const revision = db.find(id)->revision;
    auto const slot = before.slots.at(before.primitives.at(0).slot).identifier();
    write_source(source, prefix + "f 4//1 1//1 2//1\nf 2//1 3//1 4//1\n");
    EXPECT_EQ(import(first.asset).asset, first.asset);
    ASSERT_TRUE(db.find(id));
    EXPECT_GT(db.find(id)->revision, revision);
    auto const& after = *db.find(id)->get<StaticMeshAsset>();
    ASSERT_TRUE(after.canonical);
    EXPECT_TRUE(after.weld_vertices);
    EXPECT_EQ(after.slots.at(after.primitives.at(0).slot).identifier(), slot);
    EXPECT_EQ(after.primitives.at(0).mesh->indices, before.primitives.at(0).mesh->indices);
    EXPECT_EQ(before.canonical->faces.size(), 1U);
    EXPECT_EQ(after.canonical->faces.size(), 2U);
    EXPECT_EQ(build_mesh_edges(*before.canonical).size(), 4U);
    EXPECT_EQ(build_mesh_edges(*after.canonical).size(), 5U);
}

TEST(AssetsCanonicalMesh, ObjCornerAttributesAndMaterialSectionsSurviveOfflineReopen) {
    test::TestDirectory temp;
    auto const          asset = reopen_obj(temp.path(),
                                           "mtllib Mesh.mtl\nv 0 0 2\nv 2 0 2\nv 0 2 2\nv 0 0 4\nvt 0 0\nvn 0 0 1\ns 7\n"
                                           "usemtl First\nf 1/1 2//1 3\nusemtl Second\nf 2 1 4\n",
                                           "newmtl First\nKd 1 0 0\nnewmtl Second\nKd 0 0 1\n");
    ASSERT_TRUE(asset.canonical);
    auto const& mesh = *asset.canonical;
    ASSERT_EQ(mesh.faces.size(), 2U);
    ASSERT_EQ(mesh.sections.size(), 2U);
    ASSERT_EQ(asset.primitives.size(), 2U);
    expect_face(mesh, 0, {0, 1, 2});
    expect_face(mesh, 1, {1, 0, 3});
    EXPECT_EQ(mesh.faces[0].smoothing, 7U);
    EXPECT_EQ(mesh.faces[1].smoothing, 7U);
    auto const& smooth = mesh.corners.at(mesh.faces[0].first_corner);
    auto const& authored = mesh.corners.at(mesh.faces[0].first_corner + 1);
    auto const& generated = mesh.corners.at(mesh.faces[0].first_corner + 2);
    EXPECT_EQ(smooth.source_uv, 0U);
    EXPECT_EQ(xy(smooth.source_uv_value), (std::array{0.F, 0.F}));
    EXPECT_EQ(xy(smooth.uv), (std::array{0.F, 1.F}));
    EXPECT_EQ(generated.source_uv, missing_mesh_attribute);
    EXPECT_EQ(authored.source_normal, 0U);
    EXPECT_EQ(generated.source_normal, missing_mesh_attribute);
    EXPECT_EQ(smooth.source_normal, missing_mesh_attribute);
    auto const& other_side = mesh.corners.at(mesh.faces[1].first_corner + 1);
    EXPECT_EQ(other_side.point, smooth.point);
    EXPECT_EQ(xyz(other_side.normal), xyz(smooth.normal));
    EXPECT_FLOAT_EQ(smooth.normal.x, 0.F);
    EXPECT_NEAR(smooth.normal.y, 0.70710678F, 1e-6F);
    EXPECT_NEAR(smooth.normal.z, -0.70710678F, 1e-6F);
    EXPECT_EQ(xyz(authored.normal), (std::array{0.F, 0.F, -1.F}));
    EXPECT_EQ(xyz(generated.normal), xyz(authored.normal));
    EXPECT_EQ(asset.slots.at(asset.primitives.at(mesh.faces[0].section).slot).source_key, "name:First");
    EXPECT_EQ(asset.slots.at(asset.primitives.at(mesh.faces[1].section).slot).source_key, "name:Second");
    for (std::size_t i = 0; i < mesh.sections.size(); ++i) {
        EXPECT_EQ(mesh.sections[i].triangle_count, 1U);
        EXPECT_EQ(mesh.sections[i].texcoord_mask, 0U);
        expect_rebuilt_section(asset, i);
    }
}

TEST(AssetsCanonicalMesh, ColdNativeRebuildRecoversPageAncestryMaterialAssignmentsAndCollision) {
    test::TestDirectory temp;
    struct RestoreOptions {
        DerivedDataOptions previous = derived_data_options();
        ~RestoreOptions() { set_derived_data_options(previous); }
    } restore;
    DerivedDataOptions const cache{.directory = temp.path() / "products"};
    set_derived_data_options(cache);
    auto const             source = temp.path() / "Panels.obj";
    auto const             project_file = temp.path() / "Project/Panels.tproject";
    constexpr unsigned     columns = 16, rows = 8, stride = columns + 1, points = stride * (rows + 1), faces = 2 * columns * rows;
    constexpr std::array   names{"Red", "Blue"};
    std::array<AssetId, 2> materials{};
    AssetId                id;
    {
        // Spatial order deliberately differs from face order. A page-local
        // triangle number is not an authored triangle number.
        std::string obj = "mtllib Panels.mtl\nvn 0 0 1\n";
        for (unsigned section = 0; section < 2; ++section) {
            for (unsigned y = 0; y <= rows; ++y) {
                for (unsigned x = 0; x <= columns; ++x) {
                    obj += std::format("v {} {} {}\n", x + 20 * section, y, 2 + 2 * section);
                }
            }
            obj += std::format("usemtl {}\n", names[section]);
            for (unsigned i = 0; i < columns * rows; ++i) {
                unsigned const cell = (i * 67) % (columns * rows);
                unsigned const a = 1 + points * section + cell % columns + stride * (cell / columns);
                obj += std::format("f {0}//1 {1}//1 {2}//1\nf {0}//1 {2}//1 {3}//1\n", a, a + 1, a + stride + 1, a + stride);
            }
        }
        write_source(source, obj);
        write_source(temp.path() / "Panels.mtl", "newmtl Red\nKd 1 0 0\nnewmtl Blue\nKd 0 0 1\n");
        create_native_project(project_file, "Panels");
        NativeProject project(project_file);
        auto          revisions = project_asset_revisions(project);
        auto          database = project.asset_store().load_catalog();
        auto const    baseline = database;
        apply_native_import(database, read_native_import(source, AssetKind::Scene),
                            {.project_root = project_file.parent_path(),
                             .mode = ImportSourceMode::TrackOriginal,
                             .mesh_import_collision = SharedCollision::MeshTriangles});
        auto const* record = database.find(source, "mesh:name:Panels");
        ASSERT_TRUE(record);
        id = record->id;
        auto mesh = *record->get<StaticMeshAsset>();
        ASSERT_EQ(mesh.primitives.size(), 2U);
        ASSERT_EQ(mesh.slots.size(), 2U);
        // Keep assignments stable while moving both slots away from their section numbers.
        std::swap(mesh.slots[0], mesh.slots[1]);
        for (unsigned i = 0; i < 2; ++i) {
            auto const* material = database.find(source, std::string("material:name:") + names[i]);
            ASSERT_TRUE(material);
            materials[i] = material->id;
            mesh.primitives[i].slot = 1 - i;
            ASSERT_TRUE(virtual_geometry_product(mesh.primitives[i].mesh, cache).mesh);
        }
        ASSERT_TRUE(require_collision(mesh));
        database.replace(id, std::move(mesh));
        write_project_changes(project, baseline, database, revisions);
    }
    ASSERT_TRUE(std::filesystem::remove(source));
    ASSERT_TRUE(std::filesystem::remove(temp.path() / "Panels.mtl"));
    ASSERT_GT(clear_derived_data(cache), 0U);
    ASSERT_EQ(derived_data_usage(cache), 0U);

    StaticMeshAsset mesh;
    {
        NativeProject reopened(project_file);
        auto const    record = reopened.asset_store().load(id);
        ASSERT_TRUE(record.get<StaticMeshAsset>());
        mesh = *record.get<StaticMeshAsset>();
    }
    ASSERT_TRUE(mesh.canonical);
    auto const& definition = *mesh.canonical;
    ASSERT_EQ(definition.points.size(), 2 * points);
    ASSERT_EQ(definition.faces.size(), 2 * faces);
    ASSERT_EQ(definition.corners.size(), 6 * faces);
    ASSERT_EQ(mesh.primitives.size(), 2U);
    ASSERT_EQ(mesh.collision, SharedCollision::MeshTriangles);
    // Negative control for the same verifier used by --storage verify-meshes.
    mesh.primitives[0].mesh = mesh.primitives[1].mesh;
    EXPECT_THROW(verify_mesh_derivation(mesh), std::invalid_argument);
    for (auto& primitive : mesh.primitives) {
        primitive.mesh.reset();
    }
    for (unsigned section = 0; section < 2; ++section) {
        SCOPED_TRACE(section);
        auto& primitive = mesh.primitives[section];
        EXPECT_EQ(primitive.slot, 1 - section);
        EXPECT_EQ(mesh.slots.at(primitive.slot).material, materials[section]);
        primitive.mesh = std::make_shared<MeshAsset>(build_mesh_section(definition, section));
        auto const before = derived_data_usage(cache);
        auto const product = virtual_geometry_product(primitive.mesh, cache);
        ASSERT_GT(derived_data_usage(cache), before);
        auto const pages = partition_virtual_geometry(primitive.mesh, product, 32);
        ASSERT_FALSE(pages.pages.empty());
        ASSERT_EQ(pages.fine_indices.size(), 3 * pages.source_triangles.size());
        // A simplified triangle must not claim to identify a unique source face.
        bool reduced = false;
        for (auto const& page : pages.pages) {
            for (auto const& group : page.groups) {
                reduced |= group.error_m > 0.F;
                auto const start = (page.bounds.first_index + group.first_index) / 3;
                for (unsigned i = 0; i < group.index_count / 3; ++i) {
                    EXPECT_EQ(pages.source_triangles.at(start + i) == ~0U, group.error_m > 0.F);
                }
            }
        }
        EXPECT_TRUE(reduced);
        std::array<bool, faces> seen{};
        unsigned                exact = 0;
        bool                    reordered = false;
        for (std::size_t t = 0; t < pages.source_triangles.size(); ++t) {
            auto const local = pages.source_triangles[t];
            if (local == ~0U) {
                continue;
            }
            ASSERT_LT(local, faces);
            ASSERT_FALSE(seen[local]);
            seen[local] = true;
            reordered |= local != exact++;
            auto const triangle = canonical_triangle(definition, section, local);
            auto const face = section * faces + local;
            ASSERT_EQ(triangle.face, face);
            EXPECT_EQ(definition.faces.at(face).source_face, face);
            EXPECT_EQ(definition.faces.at(face).section, section);
            EXPECT_EQ(triangle.corners, (std::array{3 * face, 3 * face + 2, 3 * face + 1}));
            auto const cell = (local / 2 * 67) % (columns * rows);
            auto const a = cell % columns + stride * (cell / columns);
            // OBJ's native Z reflection reverses each loop's triangle winding.
            auto const point = local % 2 ? std::array{a, a + stride, a + stride + 1} : std::array{a, a + stride + 1, a + 1};
            for (unsigned j = 0; j < 3; ++j) {
                EXPECT_EQ(source_point(definition, triangle.corners[j]), section * points + point[j]);
                auto const vertex = pages.fine_indices.at(3 * t + j);
                ASSERT_LT(vertex, primitive.mesh->vertices.size());
                EXPECT_EQ(xyz(primitive.mesh->vertices[vertex].position),
                          (std::array{static_cast<float>(point[j] % stride + 20 * section), static_cast<float>(point[j] / stride),
                                      section ? -4.F : -2.F}));
            }
        }
        EXPECT_EQ(exact, faces);
        EXPECT_TRUE(reordered);
    }
    EXPECT_NO_THROW(verify_mesh_derivation(mesh));
    auto const before_collision = derived_data_usage(cache);
    auto const collision = require_collision(mesh);
    ASSERT_TRUE(collision);
    EXPECT_GT(derived_data_usage(cache), before_collision);
    auto const left = collision->cast({2.25F, 1.5F, -8.F}, {0, 0, 8});
    auto const right = collision->cast({22.25F, 1.5F, -8.F}, {0, 0, 8});
    ASSERT_TRUE(left);
    ASSERT_TRUE(right);
    EXPECT_NEAR(*left, .75F, 1e-5F);
    EXPECT_NEAR(*right, .5F, 1e-5F);
    EXPECT_FALSE(collision->cast({18.F, 1.5F, -8.F}, {0, 0, 8}));
}
