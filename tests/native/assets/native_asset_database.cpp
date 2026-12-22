#include "tests/support/environment.h"
#include "engine/project/native_project.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/scene/components.h"
#include "engine/scene/document_validation.h"
#include "engine/platform/png.h"
#include "engine/platform/image.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace {
using namespace tajs::assets;

// Three authored faces use the first edge. A fourth face on disconnected
// points happens to coincide with the first triangle.
CanonicalMesh incident_faces() {
    CanonicalMesh mesh;
    mesh.points = {{{0, 0, 0}, 0},  {{1, 0, 0}, 1}, {{0, 1, 0}, 2}, {{0, 0, 1}, 3},
                   {{0, -1, 0}, 4}, {{0, 0, 0}, 5}, {{1, 0, 0}, 6}, {{0, 1, 0}, 7}};
    for (auto const point : {0U, 1U, 2U, 1U, 0U, 3U, 0U, 1U, 4U, 5U, 6U, 7U}) {
        mesh.corners.push_back({.point = point, .normal = {0, 0, -1}});
    }
    for (unsigned i = 0; i < 4; ++i) {
        mesh.faces.push_back({.first_corner = 3 * i, .corner_count = 3, .source_face = i});
        mesh.triangles.push_back({i, {3 * i, 3 * i + 2, 3 * i + 1}});
    }
    mesh.sections.push_back({.triangle_count = 4});
    return mesh;
}

TEST(AssetsCanonicalMesh, EdgeIncidenceRespectsPointIdentityAndDirection) {
    auto const mesh = incident_faces();
    auto const edges = build_mesh_edges(mesh);
    ASSERT_EQ(edges.size(), 10U);
    auto const shared = std::ranges::find_if(edges, [](auto const& edge) { return edge.first_point == 0 && edge.second_point == 1; });
    ASSERT_NE(shared, edges.end());
    ASSERT_EQ(shared->uses.size(), 3U);
    for (unsigned i = 0; i < 3; ++i) {
        auto const& use = shared->uses[i];
        EXPECT_EQ(use.face, i);
        EXPECT_EQ(use.corner, 3 * i);
        EXPECT_EQ(mesh.corners.at(use.corner).point, i == 1 ? 1U : 0U);
    }
    EXPECT_EQ(std::ranges::count_if(edges, [](auto const& edge) { return edge.uses.size() == 1; }), 9);
}

TEST(AssetsCanonicalMesh, RejectsBrokenCorrespondenceBeforePublication) {
    auto            mesh = std::make_shared<CanonicalMesh>(incident_faces());
    auto            indexed = std::make_shared<MeshAsset>(build_mesh_section(*mesh, 0));
    StaticMeshAsset asset{.primitives = {{.mesh = indexed}}, .slots = {{"Default", {}, {}, {}}}, .canonical = mesh};
    AssetDatabase   database;
    auto const      id = database.create("Sheet", asset);
    // The other face's point is coincident and all the indices are in range.
    auto invalid = std::make_shared<CanonicalMesh>(*mesh);
    invalid->triangles[0].corners[0] = 9;
    asset.canonical = invalid;
    EXPECT_THROW(database.replace(id, asset), std::invalid_argument);
    asset.canonical = mesh;
    auto wrong_order = std::make_shared<MeshAsset>(*indexed);
    std::swap(wrong_order->indices[1], wrong_order->indices[2]);
    asset.primitives[0].mesh = wrong_order;
    EXPECT_THROW(database.replace(id, asset), std::invalid_argument);
    auto const* retained = database.find(id)->get<StaticMeshAsset>();
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->canonical, mesh);
    EXPECT_EQ(retained->primitives[0].mesh, indexed);
}

TEST(AssetSnapshots, TextureEncodingChecksBindingsWithoutRevalidatingScenes) {
    tajs::test::TestDirectory temp;
    auto const                path = temp.path() / "Textures.tproject";
    tajs::scene::create_native_project(path, "Textures");
    tajs::scene::NativeProject project(path);
    AssetDatabase              assets;
    auto const                 image =
        std::make_shared<ImageAsset const>(ImageAsset{tajs::platform::encode_texture_png({4, 4, std::vector<std::uint8_t>(64, 127)})});
    auto const id = assets.create("Color", Texture2DAsset{image}, "Textures");
    auto const material = assets.create("Paint", MaterialAsset{}, "Materials");
    assets.set_material_texture(material, "base_color_texture", AssetTextureBinding{id});
    std::array<NativeAssetWrite, 2> writes{{{*assets.find(id), std::nullopt, {}}, {*assets.find(material), std::nullopt, {}}}};
    project.write(writes);
    auto const before = *assets.find(id);
    auto       edit = before;
    ++edit.revision;
    auto texture = *before.get<Texture2DAsset>();
    texture.compression = TextureCompression::BC5;
    edit.payload = std::make_shared<AssetPayload>(texture);
    EXPECT_FALSE(tajs::scene::asset_edit_affects_graph_validation(before, edit));
    EXPECT_THROW(assets.replace(id, texture), std::invalid_argument);
    std::array<NativeAssetWrite, 1> change{{{edit, before.revision, {}}}};
    EXPECT_THROW(project.write(change), std::invalid_argument);
    texture.compression = TextureCompression::BC7;
    change.front().record.payload = std::make_shared<AssetPayload>(texture);
    project.write(change);
    EXPECT_EQ(project.asset_store().load(id).texture_compression(), TextureCompression::BC7);
}

TEST(AssetSnapshots, MetallicRoughnessExpressionTracksBothSourcesAndInstanceOverrides) {
    using enum RoughnessChannel;
    auto const texel = [](std::uint8_t red) {
        return std::make_shared<ImageAsset const>(ImageAsset{tajs::platform::encode_texture_png({1, 1, {red, 0, 0, 255}})});
    };
    AssetDatabase             assets;
    auto const                primary = assets.create("Gloss", Texture2DAsset{texel(191)});
    auto const                secondary = assets.create("Metallicity", Texture2DAsset{texel(102)});
    auto const                material = assets.create("Paint", MaterialAsset{});
    auto const                instance = assets.create("Paint variant", MaterialInstanceAsset{.parent = material});
    constexpr auto            slot = "metallic_roughness_texture";
    AssetTextureBinding const split{
        .texture = primary, .metallic_roughness = MetallicRoughnessExpression{.channels = {Red, Red, true}, .metallic_texture = secondary}};
    assets.set_material_texture(material, slot, split);
    auto invalid_source = split;
    invalid_source.metallic_roughness->metallic_texture = instance;
    EXPECT_THROW(assets.set_material_texture(material, slot, invalid_source), std::invalid_argument);
    invalid_source.metallic_roughness->metallic_texture = new_asset_id();
    EXPECT_THROW(assets.set_material_texture(material, slot, invalid_source), std::invalid_argument);
    EXPECT_EQ(assets.references_to(primary), std::vector{material});
    EXPECT_EQ(assets.references_to(secondary), std::vector{material});
    auto const manifest = encode_native_asset(*assets.find(material), {});
    EXPECT_EQ(inspect_native_asset(manifest).dependencies, assets.find(material)->dependencies());
    auto const restored = decode_native_asset(manifest, {});
    assets.replace(material, *restored.get<MaterialAsset>());
    tajs::test::TestDirectory temp;
    auto const                path = temp.path() / "Roughness.tproject";
    tajs::scene::create_native_project(path, "Roughness");
    tajs::scene::NativeProject            project(path);
    std::array<NativeAssetWrite, 4> const writes{{{*assets.find(primary), std::nullopt, {}},
                                                  {*assets.find(secondary), std::nullopt, {}},
                                                  {*assets.find(material), std::nullopt, {}},
                                                  {*assets.find(instance), std::nullopt, {}}}};
    project.write(writes);
    assets = project.asset_store().load_catalog();
    ASSERT_TRUE(assets.find(material)->is_deferred());
    ASSERT_TRUE(assets.find(primary)->is_deferred());
    ASSERT_TRUE(assets.find(secondary)->is_deferred());
    EXPECT_EQ(assets.references_to(secondary), std::vector{material});
    EXPECT_EQ(assets.resolve_material(material).metallic_roughness_texture.color_space, TextureColorSpace::Linear);
    auto const sampled = [&](AssetId id) { return assets.resolve_material(id).metallic_roughness_texture.image; };
    auto const readback = [](std::shared_ptr<ImageAsset const> const& image) {
        return tajs::platform::decode_texture_image(image->bytes()).pixels;
    };
    auto const first = sampled(material);
    ASSERT_TRUE(first);
    EXPECT_EQ(first, sampled(instance));
    EXPECT_EQ(readback(first), (std::vector<std::uint8_t>{255, 64, 102, 255}));

    auto       changed = *assets.find(secondary)->get<Texture2DAsset>();
    auto const revision = assets.find(secondary)->revision;
    changed.generate_mips = false;
    assets.replace(secondary, changed);
    project.write(std::array{NativeAssetWrite{*assets.find(secondary), revision, {}}});
    assets = project.asset_store().load_catalog();
    auto const separate = assets.resolve_material(instance);
    ASSERT_TRUE(separate.metallic_texture.image);
    EXPECT_FALSE(separate.metallic_texture.generate_mips);
    EXPECT_TRUE(separate.metallic_roughness_texture.generate_mips);
    EXPECT_EQ(readback(separate.metallic_texture.image), (std::vector<std::uint8_t>{255, 255, 102, 255}));
    EXPECT_EQ(readback(separate.metallic_roughness_texture.image), (std::vector<std::uint8_t>{255, 64, 255, 255}));
    EXPECT_EQ(readback(first), (std::vector<std::uint8_t>{255, 64, 102, 255}));
    changed.generate_mips = true;
    changed.image = texel(204);
    assets.replace(secondary, changed);
    auto const second = sampled(instance);
    ASSERT_TRUE(second);
    EXPECT_NE(first, second);
    EXPECT_EQ(readback(second), (std::vector<std::uint8_t>{255, 64, 204, 255}));
    EXPECT_EQ(readback(first), (std::vector<std::uint8_t>{255, 64, 102, 255}));

    assets.set_material_texture(instance, slot, AssetTextureBinding{primary});
    EXPECT_EQ(sampled(instance), assets.find(primary)->get<Texture2DAsset>()->image);
    assets.set_material_texture(instance, slot, AssetTextureBinding{});
    EXPECT_FALSE(sampled(instance));
    assets.set_material_texture(instance, slot, std::nullopt);
    EXPECT_EQ(sampled(instance), second);
}

TEST(AssetSnapshots, IndependentMetallicMappingSurvivesSharedImageAndChecksGeometry) {
    AssetDatabase  assets;
    auto           image = std::make_shared<ImageAsset const>(ImageAsset{tajs::platform::encode_texture_png({1, 1, {30, 40, 50, 255}})});
    auto const     source = assets.create("Combined", Texture2DAsset{image});
    auto const     material = assets.create("Paint", MaterialAsset{});
    constexpr auto slot = "metallic_roughness_texture";
    TextureMapping mapping{.texcoord = 1,
                           .address_u = TextureAddress::Clamp,
                           .transform = {.offset = {.2F, .5F}},
                           .sampling = {.magnification = TextureFilter::Nearest}};
    AssetTextureBinding binding{.texture = source,
                                .metallic_roughness =
                                    MetallicRoughnessExpression{.channels = {}, .metallic_texture = source, .metallic_mapping = mapping}};
    assets.set_material_texture(material, slot, binding);
    auto restored = decode_native_asset(encode_native_asset(*assets.find(material), {}), {});
    assets.replace(material, *restored.get<MaterialAsset>());
    auto const surface = assets.resolve_material(material);
    ASSERT_TRUE(surface.metallic_texture.image);
    EXPECT_EQ(texture_mapping(surface.metallic_texture), mapping);
    EXPECT_EQ(texture_mapping(surface.metallic_roughness_texture), TextureMapping{});
    MeshAsset mesh;
    mesh.texcoord_mask = 1;
    auto const authored = assets.resolve_authored_material(material);
    EXPECT_THROW(assets.validate_authored_material_geometry(mesh, authored), std::runtime_error);
    mesh.texcoord_mask = 3;
    EXPECT_NO_THROW(assets.validate_authored_material_geometry(mesh, authored));
    binding.metallic_roughness->metallic_mapping->texcoord = 2;
    EXPECT_THROW(assets.set_material_texture(material, slot, binding), std::invalid_argument);
    EXPECT_EQ(assets.resolve_material(material).metallic_texture, surface.metallic_texture);
}

TEST(AssetSnapshots, MetallicRoughnessExpressionKeepsDuplicatedSourceAssetsIndependent) {
    using enum RoughnessChannel;
    auto const texel = [](std::uint8_t red, std::uint8_t green) {
        return std::make_shared<ImageAsset const>(ImageAsset{tajs::platform::encode_texture_png({1, 1, {red, green, 0, 255}})});
    };
    AssetDatabase assets;
    auto const    primary = assets.create("Gloss", Texture2DAsset{texel(191, 102)});
    auto const    secondary = assets.duplicate(primary, "Metallicity");
    auto const    material = assets.create("Paint", MaterialAsset{});
    ASSERT_NE(primary, secondary);
    ASSERT_EQ(assets.find(primary)->get<Texture2DAsset>()->image, assets.find(secondary)->get<Texture2DAsset>()->image);
    assets.set_material_texture(material, "metallic_roughness_texture",
                                AssetTextureBinding{.texture = primary,
                                                    .metallic_roughness = MetallicRoughnessExpression{.channels = {Red, Green, true},
                                                                                                      .metallic_texture = secondary}});
    EXPECT_EQ(assets.references_to(primary), std::vector{material});
    EXPECT_EQ(assets.references_to(secondary), std::vector{material});
    auto const readback = [&] {
        auto const product = assets.resolve_material(material).metallic_roughness_texture.image;
        return tajs::platform::decode_texture_image(product->bytes()).pixels;
    };
    EXPECT_EQ(readback(), (std::vector<std::uint8_t>{255, 64, 102, 255}));

    auto updated = *assets.find(secondary)->get<Texture2DAsset>();
    updated.image = texel(25, 204);
    assets.replace(secondary, std::move(updated));
    EXPECT_EQ(readback(), (std::vector<std::uint8_t>{255, 64, 204, 255}));
}

TEST(AssetSnapshots, IsolateChangedPagesAndDependencyEdges) {
    AssetDatabase assets;
    auto const    a = assets.create("A", MaterialAsset{});
    auto const    b = assets.create("B", MaterialAsset{});
    auto const    instance = assets.create("Child", MaterialInstanceAsset{.parent = a});
    for (int i = 0; i < 130; ++i)
        assets.create("Other" + std::to_string(i), MaterialAsset{});
    auto const distant = assets.create("Distant", MaterialAsset{});
    auto const original = assets;
    assets.replace(instance, MaterialInstanceAsset{.parent = b});
    EXPECT_EQ(original.find(distant), assets.find(distant));
    EXPECT_NE(original.find(instance), assets.find(instance));
    EXPECT_EQ(original.references_to(a), std::vector{instance});
    EXPECT_TRUE(original.references_to(b).empty());
    EXPECT_TRUE(assets.references_to(a).empty());
    EXPECT_EQ(assets.references_to(b), std::vector{instance});
    EXPECT_THROW(assets.replace(instance, MaterialInstanceAsset{.parent = instance}), std::invalid_argument);
    EXPECT_EQ(assets.references_to(b), std::vector{instance});
    assets.erase(instance);
    EXPECT_TRUE(assets.references_to(b).empty());
    EXPECT_TRUE(assets.find(distant));
    EXPECT_TRUE(original.find(instance));
    assets.validate();
}

TEST(AssetSnapshots, ValidateBatchesAgainstTheFinalGraph) {
    AssetDatabase assets;
    auto const    a = assets.create("A", MaterialAsset{});
    auto const    b = assets.create("B", MaterialAsset{});
    auto const    instance = assets.create("Child", MaterialInstanceAsset{.parent = a});
    auto          first = *assets.find(a);
    auto          second = *assets.find(b);
    std::swap(first.name, second.name);
    auto const renamed = assets.with_changes(std::array{first, second});
    EXPECT_EQ(renamed.find(a)->name, "B");
    EXPECT_EQ(renamed.find(b)->name, "A");
    EXPECT_THROW(static_cast<void>(assets.with_changes({}, std::array{a})), std::invalid_argument);
    auto const stripped = assets.with_changes({}, std::array{a, instance});
    ASSERT_EQ(stripped.records().size(), 1U);
    EXPECT_EQ(stripped.records()[0].id, b);
    auto const restored = stripped.with_changes(std::array{*assets.find(instance), *assets.find(a)});
    EXPECT_EQ(restored.references_to(a), std::vector{instance});
    EXPECT_EQ(assets.find(a)->name, "A");
    restored.validate();
}

void expect(bool passed, const char* message) {
    if (!passed) {
        throw std::runtime_error(message);
    }
}

void rejects(auto&& callback, const char* message) {
    try {
        std::forward<decltype(callback)>(callback)();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void native_assets(const std::filesystem::path& folder) {
    const auto source = folder / "oak-normal.png";
    const auto read_image = [](const auto& path) {
        std::ifstream file(path, std::ios::binary);
        return std::make_shared<ImageAsset>(ImageAsset{std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file), {})});
    };
    tajs::platform::write_png(source, 1, 1, {1, 2, 3, 4});
    const auto image = read_image(source);

    AssetDatabase assets;
    const auto    texture = assets.create("Oak normal", Texture2DAsset{image, TextureColorSpace::Linear, TextureCompression::BC5, false},
                                          "Textures", source, "normal");
    const auto    wood = assets.create("Wood", MaterialAsset{}, "Materials");
    assets.set_material_texture(wood, "normal_texture", AssetTextureBinding{texture, 1, TextureAddress::Clamp});
    const auto dark = assets.create("Dark oak", MaterialInstanceAsset{.parent = wood}, "Materials");
    const auto smooth = assets.create("Smooth dark oak", MaterialInstanceAsset{.parent = dark}, "Materials");
    expect(assets.set_material_parameter(dark, "material.metallic", std::string_view("0")),
           "An override equal to the inherited value must still be authored.");
    MaterialSources sources;
    auto const      source_of = [&](MaterialProperty property) {
        static_cast<void>(assets.resolve_authored_material(smooth, &sources));
        return sources.properties.at(static_cast<unsigned>(property));
    };
    EXPECT_EQ(source_of(MaterialProperty::Metallic), dark);
    EXPECT_EQ(sources.chain, (std::vector{wood, dark, smooth}));
    EXPECT_EQ(source_of(MaterialProperty::NormalTexture), wood);
    assets.set_material_parameter(wood, "metallic", std::string_view("0.5"));
    assets.set_material_parameter(smooth, "roughness", std::string_view("0.25"));
    EXPECT_EQ(source_of(MaterialProperty::Roughness), smooth);
    const auto dark_material = assets.resolve_material(smooth);
    expect(dark_material.metallic == 0 && dark_material.roughness == .25f, "Sparse chained overrides did not resolve.");
    expect(dark_material.normal_texture.image == image && dark_material.normal_texture.texcoord == 1 &&
               dark_material.normal_texture.address_u == TextureAddress::Clamp &&
               dark_material.normal_texture.color_space == TextureColorSpace::Linear &&
               dark_material.normal_texture.compression == TextureCompression::BC5 && !dark_material.normal_texture.generate_mips,
           "The native texture lost its binding or import options.");
    assets.set_material_texture(dark, "normal_texture", AssetTextureBinding{});
    EXPECT_EQ(source_of(MaterialProperty::NormalTexture), dark);
    expect(!assets.resolve_material(smooth).normal_texture.image, "Explicitly clearing a binding must mask inheritance.");
    assets.set_material_texture(dark, "normal_texture", std::nullopt);
    EXPECT_EQ(source_of(MaterialProperty::NormalTexture), wood);
    expect(assets.resolve_material(smooth).normal_texture.image == image, "Reset must reveal the inherited texture.");

    auto triangle = std::make_shared<MeshAsset>();
    triangle->vertices.resize(3);
    triangle->vertices[1].position.x = 1;
    triangle->vertices[2].position.y = 1;
    triangle->vertices[1].uv1 = {1, 0};
    triangle->vertices[2].uv1 = {0, 1};
    for (auto& vertex : triangle->vertices) {
        vertex.normal = {0, 0, 1};
        vertex.tangent = {1, 0, 0, 1};
    }
    triangle->texcoord_mask = 1U << 1U;
    triangle->tangent_texcoord = 1U;
    triangle->max = {1, 1, 0};
    triangle->indices = {0, 1, 2};
    triangle->source_mesh_name = "ChairSeat";
    triangle->source_name_unique = true;
    auto repeated = *triangle;
    repeated.vertices.push_back(triangle->vertices.front());
    repeated.indices = {3, 1, 2};
    const auto welded = weld_mesh_vertices(repeated);
    expect(welded->vertices.size() == 3 && welded->indices == triangle->indices,
           "Exact vertex welding must remove duplicates without changing triangle order.");
    const auto                 chair = assets.create("Chair",
                                                     StaticMeshAsset{.primitives = {{triangle, 0}},
                                                                     .slots = {{"Seat", smooth, {}, {}}},
                                                                     .collision = SharedCollision::Bounds,
                                                                     .weld_vertices = true,
                                                                     .collision_padding_m = 0.25f},
                                                     "Models");
    tajs::scene::SceneDocument composition;
    const auto                 root = tajs::scene::place_mesh(composition, chair, "Chair");
    const auto                 composition_asset = assets.create("Chair and lamp", tajs::scene::capture_scene(composition, root), "Scenes");

    const auto previous = assets;
    const auto dark_revision = assets.find(dark)->revision;
    rejects([&] { assets.replace(dark, MaterialInstanceAsset{.parent = smooth}); }, "A cyclic material parent was accepted.");
    rejects([&] { assets.set_material_texture(wood, "normal_texture", AssetTextureBinding{chair}); },
            "A mesh was accepted as a material texture.");
    rejects([&] { assets.erase(wood); }, "Deleting a referenced material was accepted.");
    rejects([&] { assets.move(chair, "../Outside"); }, "An escaping asset folder was accepted.");
    expect(assets.find(dark)->revision == dark_revision && assets.resolve_material(smooth).metallic == 0,
           "A rejected operation changed the published asset state.");

    assets.rename(wood, "Oak");
    assets.move(wood, "Furniture/Finishes");
    const auto duplicate = assets.duplicate(texture, "Oak normal copy");
    expect(duplicate != texture && assets.find(duplicate)->source.empty() && assets.find(duplicate)->get<Texture2DAsset>()->image == image,
           "Asset duplication lost ID or immutable data semantics.");
    expect(previous.find(wood)->name == "Wood" && assets.find(wood)->name == "Oak", "An edit mutated the prior snapshot.");
    expect(assets.references_to(chair) == std::vector<AssetId>{composition_asset} &&
               assets.references_to(texture) == std::vector<AssetId>{wood},
           "Direct asset dependencies were not reported.");

    assets.rename(texture, "Oak normal after rename");
    assets.move(texture, "Furniture/Textures");
    expect(assets.find(source, "normal")->id == texture, "Rename or move destroyed reimport identity.");
    const auto replacement_source = folder / "replacement.png";
    tajs::platform::write_png(replacement_source, 2, 1, {4, 3, 2, 1, 10, 20, 30, 40});
    const auto replacement = read_image(replacement_source);
    assets.replace(texture, Texture2DAsset{replacement});
    expect(assets.resolve_material(smooth).normal_texture.image == replacement, "A texture replacement did not propagate.");

    auto const path = folder / "Catalog.tproject";
    tajs::scene::create_native_project(path, "Asset catalog");
    tajs::scene::NativeProject    project(path);
    auto const&                   store = project.asset_store();
    std::vector<NativeAssetWrite> writes;
    for (const auto& record : assets.records()) {
        writes.push_back({record, std::nullopt, {}});
    }
    project.write(writes);
    expect(store.find(texture)->metadata.texture_extent == TextureExtent{2, 1},
           "Registry must expose native texture dimensions before opening the bulk payload.");
    const auto snapshot = store.load_catalog();
    expect(snapshot.records().size() == assets.records().size() + 1U &&
               snapshot.find(project.descriptor().startup_scene)->kind() == AssetKind::Scene && snapshot.find(wood)->name == "Oak" &&
               snapshot.find(wood)->folder == std::filesystem::path("Furniture/Finishes") &&
               snapshot.find(texture)->revision == assets.find(texture)->revision && snapshot.find(source, "normal")->id == texture,
           "The asset database did not preserve names, paths, identity, and revisions on reopen.");
    const auto* stored = snapshot.find(chair)->get<StaticMeshAsset>();
    expect(stored->slots.front().material == smooth && stored->primitives.front().mesh->indices == triangle->indices &&
               stored->primitives.front().mesh->source_mesh_name == triangle->source_mesh_name,
           "The static mesh did not preserve its geometry and default slot assignment.");
    const auto collision = shared_collision_geometry(*stored);
    expect(stored->weld_vertices && collision && collision->minimum.x == -.25f && collision->maximum.y == 1.25f &&
               collision->triangles.empty(),
           "Authored collision bounds padding and geometry settings must survive save and reopen.");
    expect(snapshot.resolve_material(smooth).roughness == .25f && snapshot.resolve_material(smooth).metallic == 0 &&
               snapshot.resolve_material(smooth).normal_texture.image->encoded == replacement->encoded,
           "Persisted inherited values or textures changed after reopen.");
    expect(snapshot.resolve_authored_material(smooth).shading_model == ShadingModel::PhysicallyBased &&
               snapshot.find(texture)->get<Texture2DAsset>()->extent == TextureExtent{2, 1},
           "Material instances must retain their parent's shading model and textures must round-trip their extents.");
    expect(parse_asset_id(asset_id_string(smooth)) == smooth && asset_id_string(smooth).size() == 36,
           "Canonical UUID strings failed to preserve all 128 identity bits.");
    const auto moved = folder / "moved-project";
    std::filesystem::create_directories(moved);
    std::filesystem::copy_file(source, moved / source.filename(), std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy(folder / "Packs", moved / "Packs", std::filesystem::copy_options::recursive);
    std::filesystem::copy_file(path, moved / path.filename());
    auto const portable = tajs::scene::NativeProject(moved / path.filename()).asset_store().load_catalog();
    expect(portable.find(moved / source.filename(), "normal")->id == texture, "Moving the project lost its relative source metadata.");
    rejects([&] { static_cast<void>(decode_native_asset(encode_native_asset(*assets.find(texture), folder) + "x", folder)); },
            "Unexpected trailing asset document bytes were accepted.");
}
}

TEST(AssetsNativeDatabase, Contracts) {
    tajs::test::TestDirectory temp;
    auto const                folder = std::filesystem::absolute(temp.path()) / asset_id_string(new_asset_id());
    std::filesystem::create_directories(folder);
    native_assets(folder);
}
