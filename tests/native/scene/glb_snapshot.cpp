#include "tests/support/environment.h"
#include "engine/assets/gltf.h"
#include "engine/platform/atomic_file.h"
#include "engine/platform/image.h"
#include "engine/scene/glb_snapshot.h"

#include <fstream>

namespace {
using namespace tajs;
using namespace DirectX;

scene::RenderWorldSnapshot snapshot_world() {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {{{0, 0, 0}, {0, 0, 1}, {0, 0}, {1, 0, 0, 1}, {.25F, .5F}, {.1F, .2F, .3F, .4F}},
                      {{1, 0, 0}, {0, 0, 1}, {1, 0}, {1, 0, 0, 1}, {.75F, .5F}},
                      {{0, 1, 0}, {0, 0, 1}, {0, 1}, {1, 0, 0, 1}, {.25F, .75F}}};
    mesh->indices = {0, 1, 2};
    mesh->texcoord_mask = 3;
    mesh->max = {1, 1, 0};
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded = platform::encode_texture_png({.width = 1, .height = 1, .pixels = {255, 0, 128, 255}});
    scene::EvaluatedStaticMeshSection row;
    row.id = 15;
    row.mesh = mesh;
    row.material.base_color = {.2F, .5F, .7F};
    row.material.metallic = .25F;
    row.material.roughness = .3F;
    row.material.base_color_texture = {
        .image = image, .texcoord = 1, .address_u = assets::TextureAddress::Clamp, .transform = {.offset = {.2F, .3F}}};
    scene::RenderWorldSnapshot world;
    XMStoreFloat4x4(&row.transform, XMMatrixScaling(2, 3, 4) * XMMatrixTranslation(5, 6, 7));
    world.sections.push_back(row);
    row.id = 16;
    XMStoreFloat4x4(&row.transform, XMMatrixScaling(-2, 3, 4) * XMMatrixTranslation(5, 6, 7));
    world.sections.push_back(row);
    return world;
}

TEST(SceneGlbSnapshot, RoundTripsGeometryAndBasicMaterial) {
    test::TestDirectory temp;
    auto const          path = temp.path() / "Scene.glb";
    auto const          stats = scene::export_glb_snapshot(snapshot_world(), path);
    EXPECT_EQ(stats.sections, 2U);
    EXPECT_EQ(stats.images, 1U);
    auto const loaded = assets::load_gltf(path);
    ASSERT_EQ(loaded.meshes.size(), 2U);
    ASSERT_EQ(loaded.material_sources.size(), 2U);
    for (std::size_t i = 0; i < 2; ++i) {
        auto const& mesh = *loaded.meshes[i];
        ASSERT_EQ(mesh.vertices.size(), 3U);
        EXPECT_EQ(mesh.texcoord_mask, 3U);
        auto const& v = mesh.vertices.front();
        EXPECT_FLOAT_EQ(v.position.x, 5);
        EXPECT_FLOAT_EQ(v.position.y, 6);
        EXPECT_FLOAT_EQ(v.position.z, 7);
        EXPECT_FLOAT_EQ(v.normal.z, 1);
        EXPECT_FLOAT_EQ(v.uv1.x, .25F);
        EXPECT_FLOAT_EQ(v.color.w, .4F);
        EXPECT_FLOAT_EQ(v.tangent.w, i == 0 ? 1.F : -1.F);
        EXPECT_FLOAT_EQ(mesh.vertices[1].position.x, i == 0 ? 7.F : 3.F);
        EXPECT_EQ(mesh.indices[1], i == 0 ? 1U : 2U);
        auto const& material = *loaded.material_sources[i].surface;
        EXPECT_FLOAT_EQ(material.metallic, .25F);
        EXPECT_FLOAT_EQ(material.roughness, .3F);
        EXPECT_FLOAT_EQ(material.base_color.z, .7F);
        EXPECT_EQ(material.base_color_texture.texcoord, 1U);
        EXPECT_EQ(material.base_color_texture.address_u, assets::TextureAddress::Clamp);
        EXPECT_FLOAT_EQ(material.base_color_texture.transform.offset[0], .2F);
        ASSERT_TRUE(material.base_color_texture.image);
        EXPECT_EQ(platform::decode_texture_image(material.base_color_texture.image->encoded).pixels.at(2), 128U);
    }
}

TEST(SceneGlbSnapshot, RejectsIndependentMetallicMappingBeforeWriting) {
    test::TestDirectory temp;
    auto const          path = temp.path() / "Separate.glb";
    auto                world = snapshot_world();
    auto&               material = world.sections.back().material;
    material.metallic_roughness_texture.image = material.base_color_texture.image;
    material.metallic_texture = material.base_color_texture;
    EXPECT_THROW(scene::export_glb_snapshot(world, path), std::invalid_argument);
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(SceneGlbSnapshot, RefusesOverwriteAndInvalidDestinations) {
    test::TestDirectory temp;
    auto const          path = temp.path() / "keep.glb";
    std::ofstream(path) << "original";
    EXPECT_THROW(scene::export_glb_snapshot(snapshot_world(), path), std::invalid_argument);
    EXPECT_THROW(scene::export_glb_snapshot(snapshot_world(), temp.path() / "Project.tproject"), std::invalid_argument);
    EXPECT_THROW(scene::export_glb_snapshot({}, temp.path() / "empty.glb"), std::invalid_argument);
    EXPECT_FALSE(std::filesystem::exists(temp.path() / "empty.glb"));
    EXPECT_THROW(platform::write_atomic_file(
                     path, [](std::ostream& out) { out << "replacement"; }, platform::FilePublication::CreateNew),
                 std::filesystem::filesystem_error);
    std::string contents;
    std::ifstream(path) >> contents;
    EXPECT_EQ(contents, "original");
}
} // namespace
