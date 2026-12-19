#include "tests/support/environment.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/material_graph.h"

#include <stdexcept>

namespace {
using namespace tajs::assets;

TEST(AssetsMaterialGraph, TextAndGraphProduceIdenticalConstants) {
    AssetDatabase assets;
    auto const    plain = assets.create("Plain", MaterialAsset{});
    auto const    derived = assets.create("Derived", MaterialAsset{});
    ASSERT_TRUE(assets.set_material_parameter(plain, "color", ".25,.375,.5"));
    ASSERT_TRUE(assets.set_material_parameter(plain, "roughness", ".625"));
    ASSERT_TRUE(assets.set_material_parameter(
        derived, "color", R"({"version":1,"nodes":[{"read":"color"},{"constant":[0,0.25,0.5]},{"constant":0.5},{"mix":[0,1,2]}]})"));
    ASSERT_TRUE(assets.set_material_parameter(derived, "roughness",
                                              R"({"version":1,"nodes":[{"read":"roughness"},{"constant":1.25},{"scale":[0,1]}]})"));
    auto const a = assets.resolve_material(plain);
    auto const b = assets.resolve_material(derived);
    EXPECT_FLOAT_EQ(a.base_color.x, b.base_color.x);
    EXPECT_FLOAT_EQ(a.base_color.y, b.base_color.y);
    EXPECT_FLOAT_EQ(a.base_color.z, b.base_color.z);
    EXPECT_FLOAT_EQ(a.roughness, b.roughness);
    auto const child = assets.create("Instance", MaterialInstanceAsset{.parent = derived});
    ASSERT_TRUE(assets.set_material_parameter(child, "roughness",
                                              R"({"version":1,"nodes":[{"read":"roughness"},{"constant":0.5},{"scale":[0,1]}]})"));
    ASSERT_TRUE(assets.set_material_parameter(derived, "roughness", ".9"));
    EXPECT_FLOAT_EQ(assets.resolve_material(child).roughness, .3125F);
    ASSERT_TRUE(assets.set_material_parameter(child, "roughness", std::nullopt));
    EXPECT_FLOAT_EQ(assets.resolve_material(child).roughness, .9F);
}

TEST(AssetsMaterialGraph, RejectsInvalidEditsWithoutChangingTheAsset) {
    AssetDatabase assets;
    auto const    id = assets.create("Graph subject", MaterialAsset{});
    auto const    revision = assets.find(id)->revision;
    for (auto const* graph : {
             R"({"version":1,"nodes":[{"scale":[0,0]}]})",
             R"({"version":1,"nodes":[{"read":"unknown"}]})",
             R"({"version":1,"nodes":[{"read":"bump_texture"}]})",
             R"({"version":1,"nodes":[{"read":"bump_scale_m"}]})",
             R"({"version":1,"nodes":[{"constant":true}]})",
             R"({"version":1,"nodes":[{"constant":1.5}]})",
             R"({"version":1,"nodes":[{"constant":0},{"constant":[1,1,1]},{"mix":[0,1,0]}]})",
         }) {
        try {
            assets.set_material_parameter(id, "roughness", graph);
            FAIL() << "Accepted invalid material graph " << graph;
        } catch (std::invalid_argument const& error) {
            EXPECT_NE(std::string_view(error.what()).find("'roughness' node "), std::string_view::npos);
        }
    }
    EXPECT_THROW(assets.set_material_parameter(id, "roughness", R"({"version":2,"nodes":[{"constant":0}]})"), std::invalid_argument);
    EXPECT_THROW(assets.set_material_parameter(id, "roughness", "{"), std::invalid_argument);
    EXPECT_EQ(assets.find(id)->revision, revision);
    EXPECT_FLOAT_EQ(assets.resolve_material(id).roughness, .5F);
}
TEST(AssetsMaterialGraph, UnavailableScreenInputKeepsIndependentValue) {
    AssetDatabase assets;
    auto const    id = assets.create("Independent", MaterialAsset{});
    ASSERT_TRUE(assets.set_material_parameter(id, "roughness", R"({"version":1,"nodes":[{"constant":0.25}]})"));
    auto const revision = assets.find(id)->revision;
    // Author-time expressions have no screen projection, even on the primary view.
    try {
        assets.set_material_parameter(id, "metallic", R"({"version":1,"nodes":[{"screen_uv":[]}]})");
        FAIL() << "Accepted a screen-dependent operation without a projection";
    } catch (std::invalid_argument const& error) {
        std::string_view message(error.what());
        EXPECT_NE(message.find("screen_uv"), message.npos);
        EXPECT_NE(message.find("Unsupported"), message.npos);
        EXPECT_NE(message.find("metallic"), message.npos);
    }
    EXPECT_EQ(assets.find(id)->revision, revision);
    EXPECT_EQ(assets.resolve_material(id).roughness, .25F);
}
} // namespace
