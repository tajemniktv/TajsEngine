#include "tests/support/canonical_gltf.h"
#include "tests/support/environment.h"
#include "engine/assets/blend.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/collision.h"
#include "engine/assets/derived_data.h"
#include "engine/assets/native_import.h"
#include "engine/platform/subprocess.h"
#include "engine/project/project_authoring.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <string>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::assets;
using namespace tajs::scene;
namespace fs = std::filesystem;

void check_pose(MeshAsset const& mesh, bool chart) {
    using namespace DirectX;
    // Apply the first morph at half strength and move only the moving joint by +2 X.
    // The chart splits its mirrored seam. Rig.fbx has an unweighted third point.
    std::vector<XMFLOAT4X4> palette(chart ? 2 : 3);
    for (auto& joint : palette)
        XMStoreFloat4x4(&joint, XMMatrixIdentity());
    XMStoreFloat4x4(&palette[chart ? 1 : 0], XMMatrixTranslation(2, 0, 0));
    std::vector<float> weights(chart ? 1 : 2, 0.F);
    weights.front() = .5F;
    auto const                        posed = deform_mesh(mesh, weights, palette);
    std::vector<std::array<float, 3>> positions;
    for (auto const& vertex : posed.vertices)
        positions.push_back({vertex.position.x, vertex.position.y, vertex.position.z});
    std::ranges::sort(positions);
    positions.erase(std::unique(positions.begin(), positions.end()), positions.end());
    using Points = std::vector<std::array<float, 3>>;
    if (chart)
        EXPECT_EQ(positions, (Points{{-1.25F, 1, 0}, {-.5F, -1, -.5F}, {2, 1, .5F}, {2.75F, -1, 0}}));
    else
        EXPECT_EQ(positions, (Points{{0, 1, 0}, {1.5F, .25F, 0}, {2, .5F, 0}}));
}

void cold_rebuild(fs::path const& source) {
    auto const root = source.parent_path().parent_path();
    auto const file = root / "Project/Offline.tproject";
    struct RestoreOptions {
        DerivedDataOptions previous = derived_data_options();
        ~RestoreOptions() { set_derived_data_options(previous); }
    } restore;
    DerivedDataOptions const cache{.directory = root / "Cache"};
    set_derived_data_options(cache);
    AssetId mesh_id{}, local{}, scene_id{};
    {
        create_native_project(file, "Offline");
        NativeProject project(file);
        auto          revisions = project_asset_revisions(project);
        auto          database = project.asset_store().load_catalog();
        auto const    baseline = database;
        scene_id = apply_native_import(database, read_native_import(source, AssetKind::Scene),
                                       {.project_root = file.parent_path(), .mesh_import_collision = SharedCollision::MeshTriangles})
                       .asset;
        ASSERT_TRUE(scene_id);
        for (auto const& record : database.records()) {
            if (record.get<StaticMeshAsset>()) {
                ASSERT_FALSE(mesh_id);
                mesh_id = record.id;
            }
        }
        ASSERT_TRUE(mesh_id);
        auto mesh = *database.find(mesh_id)->get<StaticMeshAsset>();
        ASSERT_EQ(mesh.primitives.size(), 1U);
        local = database.create("Local finish", MaterialAsset{});
        mesh.slots.at(mesh.primitives.front().slot).material = local;
        ASSERT_TRUE(require_collision(mesh));
        database.replace(mesh_id, std::move(mesh));
        write_project_changes(project, baseline, database, revisions);
    }
    fs::rename(source.parent_path(), root / "Offline");
    ASSERT_FALSE(fs::exists(source));
    ASSERT_GT(clear_derived_data(cache), 0U);
    ASSERT_EQ(derived_data_usage(cache), 0U);

    StaticMeshAsset mesh;
    {
        NativeProject project(file);
        auto const    database = project.asset_store().load_catalog();
        ASSERT_TRUE(database.find(scene_id));
        ASSERT_TRUE(database.find(scene_id)->import_provenance);
        for (auto const& record : database.records())
            if (record.import_provenance)
                ASSERT_TRUE(record.import_provenance->snapshot.files.empty());
        ASSERT_TRUE(database.find(local));
        ASSERT_TRUE(database.find(local)->get<MaterialAsset>());
        ASSERT_TRUE(database.find(mesh_id));
        ASSERT_TRUE(database.find(mesh_id)->get<StaticMeshAsset>());
        mesh = *database.find(mesh_id)->get<StaticMeshAsset>();
    }
    ASSERT_TRUE(mesh.canonical);
    ASSERT_EQ(mesh.primitives.size(), 1U);
    auto& primitive = mesh.primitives.front();
    EXPECT_EQ(mesh.slots.at(primitive.slot).material, local);
    EXPECT_EQ(mesh.collision, SharedCollision::MeshTriangles);
    auto const& definition = *mesh.canonical;
    bool const  chart = source.extension() == ".glb";
    bool const  patch = source.extension() == ".pbrt";
    auto const  triangles = chart || patch ? 2U : 1U;
    auto const  counts = mesh_element_counts(definition);
    EXPECT_EQ(counts.points, triangles + 2U);
    EXPECT_EQ(counts.faces, chart ? 2U : 1U);
    EXPECT_EQ(counts.corners, chart ? 6U : patch ? 4U : 3U);

    // Prevent saved render streams from satisfying any of the following product requests.
    primitive.mesh.reset();
    primitive.mesh = std::make_shared<MeshAsset>(build_mesh_section(definition, 0));
    verify_mesh_derivation(mesh);
    auto const& rebuilt = *primitive.mesh;
    ASSERT_EQ(rebuilt.indices.size(), 3U * triangles);
    if (chart || source.extension() == ".fbx") {
        ASSERT_EQ(rebuilt.skin_vertices.size(), rebuilt.vertices.size());
        ASSERT_EQ(rebuilt.morph_targets.size(), chart ? 1U : 2U);
        check_pose(rebuilt, chart);
    }
    for (unsigned i = 0; i < triangles; ++i) {
        auto const triangle = canonical_triangle(definition, 0, i);
        EXPECT_EQ(triangle.face, chart ? i : 0U);
        if (patch)
            EXPECT_EQ(triangle.corners, (i ? std::array{0U, 3U, 2U} : std::array{0U, 2U, 1U}));
    }

    // In mesh space each fixture covers this point on the XY plane.
    DirectX::XMFLOAT3 const origin = chart ? DirectX::XMFLOAT3{.5F, -.5F, -2.F} : DirectX::XMFLOAT3{.25F, .125F, -2.F};
    DirectX::XMFLOAT3 const outside{2, 2, -2};
    DirectX::XMFLOAT4X4     identity;
    DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
    renderer::RayAcceleration rays;
    std::array const          instances{renderer::RayInstanceInput{renderer::build_ray_blas(primitive.mesh), identity, 1}};
    rays.set_instances(instances);
    auto const hit = rays.trace_nearest({origin, {0, 0, 1}});
    ASSERT_TRUE(hit);
    EXPECT_NEAR(hit->distance, 2.F, 1e-5F);
    EXPECT_EQ(hit->triangle, 0U);
    EXPECT_FALSE(rays.trace_any({outside, {0, 0, 1}}));
    auto const before = derived_data_usage(cache);
    auto const collision = require_collision(mesh);
    ASSERT_TRUE(collision);
    EXPECT_GT(derived_data_usage(cache), before);
    auto const cast = collision->cast(origin, {0, 0, 4});
    ASSERT_TRUE(cast);
    EXPECT_NEAR(*cast, .5F, 1e-5F);
    EXPECT_FALSE(collision->cast(outside, {0, 0, 4}));
}

class AssetsOfflineGeometry : public testing::Test {
protected:
    test::TestDirectory temp;
    fs::path            directory = temp.path() / "Source";
    void SetUp() override { fs::create_directories(directory); }
};

TEST_F(AssetsOfflineGeometry, Obj) {
    auto const source = directory / "Panel.obj";
    std::ofstream(source) << "mtllib Panel.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl Red\nf 1 2 3\n";
    std::ofstream(directory / "Panel.mtl") << "newmtl Red\nKd 1 0 0\n";
    cold_rebuild(source);
}

TEST_F(AssetsOfflineGeometry, Gltf) {
    auto const source = directory / "Chart.glb";
    test::write_canonical_gltf(source);
    cold_rebuild(source);
}

TEST_F(AssetsOfflineGeometry, Fbx) {
    auto const source = directory / "Rig.fbx";
    fs::copy_file(test::fixtures() / "fbx/Rig.fbx", source);
    cold_rebuild(source);
}

TEST_F(AssetsOfflineGeometry, Pbrt) {
    auto const source = directory / "Panel.pbrt";
    std::ofstream(source) << R"(WorldBegin
ReverseOrientation
Shape "bilinearmesh" "point3 P" [0 0 0 1 0 0 0 1 0 1 1 0] "point2 uv" [0 0 1 0 0 1 1 1]
)";
    cold_rebuild(source);
}

TEST_F(AssetsOfflineGeometry, Blender) {
    fs::path blender;
    try {
        blender = find_blender_executable();
    } catch (std::runtime_error const& error) {
        GTEST_SKIP() << error.what();
    }
    auto const                  source = directory / "Panel.blend";
    std::array<std::wstring, 8> args{L"--background",
                                     L"--factory-startup",
                                     L"--disable-autoexec",
                                     L"--python-exit-code",
                                     L"1",
                                     L"--python-expr",
                                     LR"(import bpy,os
bpy.ops.wm.read_factory_settings(use_empty=True)
mesh=bpy.data.meshes.new('Panel')
mesh.from_pydata([(0,0,0),(1,0,0),(0,0,1)],[],[(0,1,2)])
mesh.update()
bpy.context.scene.collection.objects.link(bpy.data.objects.new('Panel',mesh))
bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath('Panel.blend'))
)",
                                     L"--"};
    auto const                  process = platform::run_process(blender, args, directory, std::chrono::minutes(1));
    ASSERT_EQ(process.exit_code, 0U) << process.output;
    ASSERT_TRUE(fs::exists(source));
    cold_rebuild(source);
}
} // namespace
