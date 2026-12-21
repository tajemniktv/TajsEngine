#include "tests/support/canonical_gltf.h"
#include "tests/support/environment.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/native_import.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/animation.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>
#include <string_view>

namespace {
using namespace tajs;
using namespace assets;
using namespace scene;
using namespace DirectX;

constexpr std::array authored_indices{0U, 1U, 2U, 0U, 2U, 3U};
constexpr std::array native_indices{0U, 2U, 1U, 0U, 3U, 2U};
constexpr std::array bind_positions{XMFLOAT3{-1, -1, 0}, XMFLOAT3{1, -1, 0}, XMFLOAT3{1, 1, 0}, XMFLOAT3{-1, 1, 0}};
constexpr std::array morph_deltas{XMFLOAT3{0, 0, -1}, XMFLOAT3{.5F, 0, 0}, XMFLOAT3{0, 0, 1}, XMFLOAT3{-.5F, 0, 0}};
// At t=1, add half a morph delta and +2 X times the moving joint's weight.
constexpr std::array posed_positions{XMFLOAT3{-.5F, -1, -.5F}, XMFLOAT3{2.75F, -1, 0}, XMFLOAT3{2, 1, .5F}, XMFLOAT3{-1.25F, 1, 0}};
constexpr std::array uv0{XMFLOAT2{0, 0}, XMFLOAT2{1, 0}, XMFLOAT2{1, 1}, XMFLOAT2{1, 0}};
constexpr std::array uv1{XMFLOAT2{.125F, .25F}, XMFLOAT2{.75F, .25F}, XMFLOAT2{.75F, .875F}, XMFLOAT2{.125F, .875F}};
constexpr std::array alpha{.25F, 1.F, .75F, 0.F};
constexpr std::array joint_one_weight{.25F, .75F, .5F, 0.F};

struct ReopenedImport {
    AssetDatabase database;
    AssetId       mesh, scene;
};

ReopenedImport reopen_gltf(std::filesystem::path const& directory, std::string_view name, bool authored_tangents = false) {
    auto const source = directory / "Source" / name;
    auto const project_file = directory / "Project/Geometry.tproject";
    test::write_canonical_gltf(source, authored_tangents);
    AssetId mesh_id, scene_id;
    {
        create_native_project(project_file, "Canonical glTF test");
        NativeProject project(project_file);
        auto          revisions = project_asset_revisions(project);
        auto          database = project.asset_store().load_catalog();
        auto const    baseline = database;
        auto const    imported =
            apply_native_import(database, read_native_import(source, AssetKind::Scene), {.project_root = project_file.parent_path()});
        scene_id = imported.asset;
        test::require(static_cast<bool>(scene_id), "Could not import standalone glTF.");
        auto const* mesh = database.find(source, "mesh:name:Mirrored chart");
        test::require(mesh != nullptr, "Standalone glTF import did not publish the named mesh.");
        mesh_id = mesh->id;
        write_project_changes(project, baseline, database, revisions);
    }
    std::filesystem::rename(source.parent_path(), directory / "Source offline");
    test::require(!std::filesystem::exists(source), "The glTF document and buffers must be offline during reopen.");
    NativeProject project(project_file);
    return {project.asset_store().load_catalog(), mesh_id, scene_id};
}

std::array<float, 2> xy(XMFLOAT2 value) { return {value.x, value.y}; }
std::array<float, 3> xyz(XMFLOAT3 value) { return {value.x, value.y, value.z}; }
std::array<float, 4> xyzw(XMFLOAT4 value) { return {value.x, value.y, value.z, value.w}; }

void expect_vertex_attributes(MeshVertex const& vertex, unsigned point) {
    EXPECT_EQ(xyz(vertex.normal), (std::array{0.F, 0.F, -1.F}));
    EXPECT_EQ(xy(vertex.uv), xy(uv0[point]));
    EXPECT_EQ(xy(vertex.uv1), xy(uv1[point]));
    EXPECT_EQ(xyzw(vertex.color), (std::array{1.F, 1.F, 1.F, alpha[point]}));
}

void expect_deformation(MeshAsset const& mesh, unsigned vertex, unsigned point) {
    ASSERT_EQ(mesh.skin_vertices.size(), mesh.vertices.size());
    auto const skin = mesh.skin_vertices.at(vertex);
    auto const moving_weight = joint_one_weight[point];
    ASSERT_EQ(skin.count, moving_weight == 0 ? 1U : 2U);
    auto const& fixed = mesh.skin_influences.at(skin.first);
    EXPECT_EQ(fixed.joint, 0U);
    EXPECT_FLOAT_EQ(fixed.weight, 1.F - moving_weight);
    if (skin.count == 2U) {
        auto const& moving = mesh.skin_influences.at(skin.first + 1U);
        EXPECT_EQ(moving.joint, 1U);
        EXPECT_FLOAT_EQ(moving.weight, moving_weight);
    }
    ASSERT_EQ(mesh.morph_targets.size(), 1U);
    auto const& morph = mesh.morph_targets.front();
    ASSERT_EQ(morph.positions.size(), mesh.vertices.size());
    EXPECT_EQ(xyz(morph.positions.at(vertex)), xyz(morph_deltas[point]));
    EXPECT_TRUE(morph.normals.empty());
    EXPECT_TRUE(morph.tangents.empty());
}

void expect_bind_product(MeshAsset const& mesh, bool authored_tangents) {
    EXPECT_EQ(mesh.topology, MeshTopology::Triangles);
    EXPECT_EQ(mesh.texcoord_mask, 3U);
    EXPECT_EQ(mesh.tangent_texcoord, 0U);
    EXPECT_FALSE(mesh.recompute_deformed_normals);
    ASSERT_EQ(mesh.vertices.size(), authored_tangents ? 4U : 6U);
    ASSERT_EQ(mesh.indices.size(), native_indices.size());
    EXPECT_EQ(mesh.indices[0] == mesh.indices[3], authored_tangents);
    EXPECT_EQ(mesh.indices[1] == mesh.indices[5], authored_tangents);
    for (std::size_t i = 0; i < native_indices.size(); ++i) {
        SCOPED_TRACE(i);
        auto const  point = native_indices[i];
        auto const  index = mesh.indices[i];
        auto const& vertex = mesh.vertices.at(index);
        EXPECT_EQ(xyz(vertex.position), xyz(bind_positions[point]));
        expect_vertex_attributes(vertex, point);
        // dP/du for ABC is +X with -Z normal and +Y bitangent. For ACD
        // it is +Y with the same normal and +X bitangent.
        auto const tangent = authored_tangents ? std::array{-1.F, 0.F, 0.F, 1.F}
                             : i < 3U          ? std::array{1.F, 0.F, 0.F, -1.F}
                                               : std::array{0.F, 1.F, 0.F, 1.F};
        EXPECT_EQ(xyzw(vertex.tangent), tangent);
        expect_deformation(mesh, index, point);
    }
}

void expect_definition(CanonicalMesh const& mesh, bool authored_tangents) {
    ASSERT_EQ(mesh.indexed.size(), 1U);
    auto const& section = mesh.indexed.front();
    ASSERT_TRUE(section.source);
    auto const counts = mesh_element_counts(mesh);
    EXPECT_EQ(counts.points, 4U);
    EXPECT_EQ(counts.faces, 2U);
    EXPECT_EQ(counts.corners, 6U);
    EXPECT_TRUE(section.has_normals);
    EXPECT_TRUE(section.has_colors);
    EXPECT_EQ(section.has_tangents, authored_tangents);
    auto const& source = *section.source;
    EXPECT_EQ(source.texcoord_mask, 3U);
    EXPECT_EQ(source.tangent_texcoord, 0U);
    EXPECT_TRUE(std::ranges::equal(source.indices, authored_indices));
    ASSERT_EQ(source.vertices.size(), bind_positions.size());
    for (unsigned point = 0; point < bind_positions.size(); ++point) {
        SCOPED_TRACE(point);
        auto const& vertex = source.vertices[point];
        EXPECT_EQ(xyz(vertex.position), xyz(bind_positions[point]));
        expect_vertex_attributes(vertex, point);
        expect_deformation(source, point, point);
    }
    auto const edges = build_mesh_edges(mesh);
    EXPECT_EQ(edges.size(), 5U);
    auto const diagonal = std::ranges::find_if(edges, [](MeshEdge const& edge) { return edge.first_point == 0 && edge.second_point == 2; });
    ASSERT_NE(diagonal, edges.end());
    ASSERT_EQ(diagonal->uses.size(), 2U);
    EXPECT_EQ(diagonal->uses[0].face, 0U);
    EXPECT_EQ(diagonal->uses[0].corner, 2U);
    EXPECT_EQ(diagonal->uses[1].face, 1U);
    EXPECT_EQ(diagonal->uses[1].corner, 3U);
    auto const first = canonical_triangle(mesh, 0, 0);
    auto const second = canonical_triangle(mesh, 0, 1);
    EXPECT_EQ(first.face, 0U);
    EXPECT_EQ(first.corners, (std::array{0U, 2U, 1U}));
    EXPECT_EQ(second.face, 1U);
    EXPECT_EQ(second.corners, (std::array{3U, 5U, 4U}));
}

void expect_pose(MeshAsset const& mesh, std::array<XMFLOAT3, 4> const& positions, XMMATRIX const& transform) {
    ASSERT_EQ(mesh.indices.size(), native_indices.size());
    ASSERT_EQ(mesh.vertices.size(), 6U);
    for (std::size_t i = 0; i < native_indices.size(); ++i) {
        SCOPED_TRACE(i);
        auto const  point = native_indices[i];
        auto const& vertex = mesh.vertices.at(mesh.indices[i]);
        XMFLOAT3    world_position;
        XMStoreFloat3(&world_position, XMVector3TransformCoord(XMLoadFloat3(&vertex.position), transform));
        auto const expected = positions[point];
        EXPECT_NEAR(world_position.x, expected.x, 1e-6F);
        EXPECT_NEAR(world_position.y, expected.y, 1e-6F);
        EXPECT_NEAR(world_position.z, expected.z, 1e-6F);
        expect_vertex_attributes(vertex, point);
        EXPECT_FLOAT_EQ(vertex.tangent.w, i < 3U ? -1.F : 1.F);
    }
}
} // namespace

TEST(AssetsCanonicalGltf, MirroredChartSurvivesOfflineReopenAndRebuild) {
    test::TestDirectory temp;
    for (auto const name : {"Chart.gltf", "Chart.glb"}) {
        SCOPED_TRACE(name);
        auto const  imported = reopen_gltf(temp.path() / (std::string(name) + " project"), name);
        auto const* record = imported.database.find(imported.mesh);
        ASSERT_TRUE(record);
        auto const* asset = record->get<StaticMeshAsset>();
        ASSERT_TRUE(asset && asset->canonical) << "An indexed glTF must retain its definition independently of its tangent-split product.";
        expect_definition(*asset->canonical, false);
        ASSERT_EQ(asset->primitives.size(), 1U);
        ASSERT_TRUE(asset->primitives.front().mesh);
        EXPECT_EQ(asset->slots.at(asset->primitives.front().slot).source_key, "name:Vertex alpha");
        expect_bind_product(*asset->primitives.front().mesh, false);

        auto const rebuilt = build_mesh_section(*asset->canonical, 0);
        expect_bind_product(rebuilt, false);
        std::array<XMFLOAT4X4, 2> palette{};
        XMStoreFloat4x4(&palette[0], XMMatrixIdentity());
        XMStoreFloat4x4(&palette[1], XMMatrixTranslation(2.F, 0.F, 0.F));
        expect_pose(deform_mesh(rebuilt, std::array{.5F}, palette), posed_positions, XMMatrixIdentity());

        // Exercise the saved rig and clip through ordinary Scene extraction.
        auto const* scene = imported.database.find(imported.scene);
        ASSERT_TRUE(scene);
        auto const* scene_asset = scene->get<SceneAsset>();
        ASSERT_TRUE(scene_asset);
        AnimationSystem animation(AnimationSystem::Playback::Manual);
        auto const      bind = extract_render_world(scene_asset->graph, imported.database, &animation);
        ASSERT_EQ(bind.sections.size(), 1U);
        auto const& rest_section = bind.sections.front();
        ASSERT_TRUE(rest_section.mesh);
        EXPECT_FLOAT_EQ(rest_section.material.alpha_cutoff, .5F);
        EXPECT_FLOAT_EQ(rest_section.material.opacity, 1.F);
        expect_pose(*rest_section.mesh, bind_positions, XMLoadFloat4x4(&rest_section.transform));
        auto const players = animation.playback();
        ASSERT_EQ(players.size(), 1U);
        animation.seek(players.front().entity, 1.F);
        auto const posed = extract_render_world(scene_asset->graph, imported.database, &animation);
        ASSERT_EQ(posed.sections.size(), 1U);
        auto const& posed_section = posed.sections.front();
        ASSERT_TRUE(posed_section.mesh);
        expect_pose(*posed_section.mesh, posed_positions, XMLoadFloat4x4(&posed_section.transform));
    }
}

TEST(AssetsCanonicalGltf, AuthoredTangentsRemainAuthoritative) {
    test::TestDirectory temp;
    auto const          imported = reopen_gltf(temp.path(), "Authored.glb", true);
    auto const*         record = imported.database.find(imported.mesh);
    ASSERT_TRUE(record);
    auto const* asset = record->get<StaticMeshAsset>();
    ASSERT_TRUE(asset && asset->canonical);
    expect_definition(*asset->canonical, true);
    ASSERT_EQ(asset->primitives.size(), 1U);
    ASSERT_TRUE(asset->primitives.front().mesh);
    expect_bind_product(*asset->primitives.front().mesh, true);
    expect_bind_product(build_mesh_section(*asset->canonical, 0), true);
}

TEST(AssetsCanonicalGltf, RejectsStaleSectionEvenWhenBindPositionsMatch) {
    test::TestDirectory temp;
    auto const          imported = reopen_gltf(temp.path(), "Split.glb");
    auto const*         record = imported.database.find(imported.mesh);
    ASSERT_TRUE(record);
    ASSERT_TRUE(record->get<StaticMeshAsset>());
    auto const& mesh = *record->get<StaticMeshAsset>();
    ASSERT_TRUE(mesh.canonical);
    ASSERT_EQ(mesh.primitives.size(), 1U);
    ASSERT_TRUE(mesh.primitives.front().mesh);
    auto const& bind = *mesh.primitives.front().mesh;
    ASSERT_EQ(bind.indices.size(), 6U);
    auto const split = bind.indices.at(3);
    ASSERT_NE(split, bind.indices.at(0));
    auto const encode = [&](StaticMeshAsset value) {
        auto edited = *record;
        edited.payload = std::make_shared<AssetPayload>(std::move(value));
        return encode_native_asset(edited, {});
    };
    ASSERT_NO_THROW(encode(mesh));
    auto changed = mesh;
    changed.canonical.reset();
    EXPECT_THROW(encode(changed), std::invalid_argument);
    auto const reject = [&](auto change) {
        auto product = std::make_shared<MeshAsset>(bind);
        change(*product);
        changed = mesh;
        changed.primitives.front().mesh = std::move(product);
        EXPECT_THROW(encode(changed), std::invalid_argument);
    };
    reject([](MeshAsset& product) { product.tangent_texcoord = 1; });
    reject([&](MeshAsset& product) { product.vertices.at(split).color.w = 1.F; });
    reject([&](MeshAsset& product) { product.morph_targets.at(0).positions.at(split).z = 1.F; });
    reject([&](MeshAsset& product) { product.skin_vertices.at(split) = product.skin_vertices.at(bind.indices.at(2)); });
}

TEST(AssetsCanonicalGltf, VerificationRejectsTheWrongSideOfAGeneratedTangentSeam) {
    test::TestDirectory temp;
    auto const          imported = reopen_gltf(temp.path(), "Seam.glb");
    auto const*         record = imported.database.find(imported.mesh);
    ASSERT_TRUE(record && record->get<StaticMeshAsset>());
    auto mesh = *record->get<StaticMeshAsset>();
    ASSERT_NO_THROW(verify_mesh_derivation(mesh));
    auto stale = std::make_shared<MeshAsset>(*mesh.primitives.at(0).mesh);
    // Both are point A, with identical position, UV, normal, color, skin and
    // morph deltas. A comparison of the authored attributes alone misses this.
    auto const first = stale->indices.at(0);
    auto const second = stale->indices.at(3);
    ASSERT_EQ(stale->vertices.at(first).tangent.w, -1.F);
    ASSERT_EQ(stale->vertices.at(second).tangent.w, 1.F);
    stale->indices.at(3) = first;
    mesh.primitives.front().mesh = std::move(stale);
    EXPECT_THROW(verify_mesh_derivation(mesh), std::invalid_argument);
}

TEST(AssetsCanonicalGltf, SectionLocalPointsStayDistinctAcrossCoincidentBoundaries) {
    test::TestDirectory temp;
    auto const          imported = reopen_gltf(temp.path(), "Sections.glb");
    auto const*         record = imported.database.find(imported.mesh);
    ASSERT_TRUE(record && record->get<StaticMeshAsset>() && record->get<StaticMeshAsset>()->canonical);
    auto       mesh = *record->get<StaticMeshAsset>()->canonical;
    auto const surface = mesh.indexed.at(0);
    auto       line = std::make_shared<MeshAsset>();
    line->topology = MeshTopology::Lines;
    line->shading = MeshShading::Unlit;
    line->vertices.resize(2);
    line->vertices[1].position.x = line->max.x = 1;
    line->indices = {1, 0};
    mesh.indexed.push_back({.source = line});
    mesh.indexed.push_back(surface);
    auto const counts = mesh_element_counts(mesh);
    EXPECT_EQ(counts.points, 10U);
    EXPECT_EQ(counts.faces, 4U);
    EXPECT_EQ(counts.corners, 12U);
    EXPECT_THROW(canonical_triangle(mesh, 1, 0), std::out_of_range);
    EXPECT_THROW(canonical_triangle(mesh, 0, 2), std::out_of_range);
    auto const mapped = canonical_triangle(mesh, 2, 0);
    EXPECT_EQ(mapped.face, 2U);
    EXPECT_EQ(mapped.corners, (std::array{6U, 8U, 7U}));
    EXPECT_EQ(build_mesh_section(mesh, 1).indices, line->indices);
    auto const edges = build_mesh_edges(mesh);
    ASSERT_EQ(edges.size(), 10U);
    auto const diagonal = std::ranges::find_if(edges, [](auto const& e) { return e.first_point == 6 && e.second_point == 8; });
    ASSERT_NE(diagonal, edges.end());
    ASSERT_EQ(diagonal->uses.size(), 2U);
    EXPECT_EQ(diagonal->uses[0].face, 2U);
    EXPECT_EQ(diagonal->uses[1].face, 3U);
}
