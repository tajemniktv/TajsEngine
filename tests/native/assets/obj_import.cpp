#include "tests/support/environment.h"
#include "engine/assets/obj.h"
#include "engine/assets/native_import.h"
#include "engine/platform/image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;
using Path = std::filesystem::path;

using tajs::test::require;

bool near(float a, float b, float tolerance = 0.0001F) { return std::abs(a - b) <= tolerance; }

void write(Path const& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
    require(static_cast<bool>(output), "Could not write an OBJ test source.");
}

assets::ModelSource load(Path const& directory, std::string_view name, std::string_view text) {
    auto const file = directory / name;
    write(file, text);
    return assets::load_obj(file);
}

void rejected(Path const& directory, std::string_view text, std::string_view expected) {
    try {
        static_cast<void>(load(directory, "rejected.obj", text));
    } catch (std::exception const& error) {
        require(std::string_view(error.what()).find(expected) != std::string_view::npos,
                std::string("OBJ rejection must identify the failed contract: ") + error.what());
        return;
    }
    throw std::runtime_error("Invalid or unsupported OBJ source was silently accepted.");
}

double dot(DirectX::XMFLOAT3 a, DirectX::XMFLOAT3 b) { return double(a.x) * b.x + double(a.y) * b.y + double(a.z) * b.z; }

void frames(assets::ModelSource const& source) {
    for (auto const& mesh : source.meshes) {
        require(!mesh->vertices.empty() && mesh->indices.size() % 3 == 0, "Imported primitives must contain complete triangles.");
        for (auto const& vertex : mesh->vertices) {
            DirectX::XMFLOAT3 const tangent{vertex.tangent.x, vertex.tangent.y, vertex.tangent.z};
            require(std::abs(dot(vertex.normal, vertex.normal) - 1) < 0.0001 && std::abs(dot(tangent, tangent) - 1) < 0.0001 &&
                        std::abs(dot(vertex.normal, tangent)) < 0.0001 && std::abs(vertex.tangent.w) == 1,
                    "OBJ normals and tangents must form finite unit orthogonal frames with signed handedness.");
        }
        for (auto const index : mesh->indices) {
            require(index < mesh->vertices.size(), "Imported indices must reference native vertices.");
        }
    }
}

void fixture(Path const& source_directory) {
    std::set<Path> observed;
    auto const     source = assets::load_obj(source_directory / "Workshop.obj", [&](Path const& path, auto bytes) {
        require(!bytes.empty() && !path.has_root_path(), "Import observers must receive source-relative dependency bytes.");
        require(observed.insert(path).second, "The same OBJ source dependency must not be observed twice.");
    });
    require(source.format == assets::ModelFormat::Obj && source.mesh_sources.size() == 2 && source.meshes.size() == 3 &&
                source.instances.size() == 3 && source.nodes.size() == 2 && source.images.size() == 6 && observed.size() == 6,
            "The workshop must produce two native meshes, three primitives, shared materials, and complete source/derived textures.");
    require(source.mesh_sources[0].key == "name:Panel" && source.mesh_sources[1].key == "name:Corner" &&
                source.mesh_sources[1].primitives == std::vector<std::size_t>{1, 2},
            "Named OBJ objects and their material slots need stable source keys.");
    require(source.material_sources[0].surface == source.material_sources[2].surface && source.material_sources[0].key == "name:Painted" &&
                source.material_sources[1].key == "name:Brushed",
            "Repeated material use must share one imported surface identity.");
    auto const& panel = *source.meshes[0];
    require(panel.indices.size() == 9 && panel.texcoord_mask == 3 && panel.tangent_texcoord == 1,
            "A concave pentagon must triangulate to three triangles and retain two transformed UV sets.");
    double area = 0;
    for (std::size_t i = 0; i < panel.indices.size(); i += 3) {
        auto const a = panel.vertices[panel.indices[i]].position;
        auto const b = panel.vertices[panel.indices[i + 1]].position;
        auto const c = panel.vertices[panel.indices[i + 2]].position;
        auto const signed_area = double(b.x - a.x) * (c.y - a.y) - double(b.y - a.y) * (c.x - a.x);
        require(signed_area < 0, "OBJ triangle winding must reverse under the Z reflection.");
        area -= signed_area * 0.5;
    }
    require(std::abs(area - 3) < 0.0001, "Concave triangulation must preserve polygon area without filling its cutout.");
    auto const upper = std::ranges::find_if(panel.vertices, [](auto const& v) { return v.position.x == 2 && v.position.y == 2; });
    require(upper != panel.vertices.end() && near(upper->uv.x, 1) && near(upper->uv.y, 0) && near(upper->uv1.x, 2) &&
                near(upper->uv1.y, -1) && near(upper->normal.z, -1),
            "OBJ UV origin conversion and MTL texture scaling must agree with reflected normals.");
    for (auto mesh_index : {1U, 2U}) {
        auto const& vertices = source.meshes[mesh_index]->vertices;
        auto const  vertex =
            std::ranges::find_if(vertices, [](auto const& v) { return v.position.x == 0 && v.position.y == 0 && v.position.z == -1; });
        require(vertex != vertices.end() && near(vertex->normal.y, std::sqrt(0.5F)) && near(vertex->normal.z, -std::sqrt(0.5F)),
                "Smoothing groups must cross material and UV seams without losing coordinate conversion.");
    }
    auto const& painted = *source.material_sources[0].surface;
    require(painted.alpha_blend && painted.opacity == 0.8F && painted.transmission == 0 && painted.normal_texture.texcoord == 1 &&
                painted.base_color_texture.address_u == assets::TextureAddress::Clamp && painted.normal_texture.image &&
                painted.normal_texture.color_space == assets::TextureColorSpace::Linear,
            "MTL dissolve, texture addressing, height maps, and independent normal UVs must map to native material data.");
    auto const color = platform::decode_texture_image(painted.base_color_texture.image->encoded);
    require(color.width == 2 && color.height == 2 && color.pixels[0] == 255 && color.pixels[1] == 40 && color.pixels[3] == 255 &&
                color.pixels[7] == 128 && color.pixels[11] == 64 && color.pixels[15] == 0,
            "Diffuse and opacity packing must preserve color and all four alpha values.");
    require(painted.base_color_texture.image->encoded[0] == 137, "Derived import textures must use lossless native PNG payloads.");
    auto const& brushed = *source.material_sources[1].surface;
    auto const& recipe = source.material_sources[1].metallic_roughness;
    require(recipe && recipe->channels.roughness == assets::RoughnessChannel::Green &&
                recipe->channels.metallic == assets::RoughnessChannel::Blue && !recipe->metallic &&
                std::ranges::contains(source.images, recipe->primary.image, &assets::ModelImageSource::image),
            "The source catalog must retain the shared image and both authored channels of the roughness recipe.");
    auto const packed = platform::decode_texture_image(brushed.metallic_roughness_texture.image->encoded);
    require(near(brushed.roughness, 0.65F) && near(brushed.metallic, 0.9F) && packed.pixels[1] == 32 && packed.pixels[2] == 220 &&
                brushed.metallic_roughness_texture.color_space == assets::TextureColorSpace::Linear,
            "MTL roughness and metalness maps must occupy native green/blue channels and retain explicit factors.");
    frames(source);
}

void geometry_cases(Path const& directory) {
    constexpr std::string_view points = "v 0 0 1\nv 1 0 1\nv 0 1 1\n";
    auto explicit_normals = load(directory, "explicit.obj", std::string(points) + "vn 0 0 5\ns 1\nf -3//1 -2//1 -1//1\n");
    require(explicit_normals.meshes[0]->texcoord_mask == 0 && explicit_normals.meshes[0]->vertices[0].normal.z == -1,
            "Explicit normal indices must normalize and reflect without inventing texture coordinates.");
    frames(explicit_normals);
    auto flat = load(directory, "flat.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\ns off\nf 1 2 3\nf 1 4 2\n");
    require(flat.meshes[0]->vertices.size() == 6, "Flat faces must keep separate normal/tangent seams.");
    auto smooth = load(directory, "smooth.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\ns 1\nf 1 2 3\nf 1 4 2\n");
    require(smooth.meshes[0]->vertices.size() == 4, "A smoothing group must share compatible vertices across adjacent triangles.");
    frames(smooth);
    auto mirrored =
        load(directory, "mirror.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nv -1 0 0\nvt 0 0\nvt 1 0\nvt 0 1\ns 1\nf 1/1 2/2 3/3\nf 1/1 3/3 4/2\n");
    require(mirrored.meshes[0]->vertices.size() == 6, "Opposite tangent handedness must split shared OBJ corners.");
    bool positive = false, negative = false;
    for (auto const& vertex : mirrored.meshes[0]->vertices) {
        positive = positive || vertex.tangent.w > 0;
        negative = negative || vertex.tangent.w < 0;
    }
    require(positive && negative, "Mirrored UV islands require both tangent handedness signs.");
    frames(mirrored);
    auto repeated = load(directory, "names.obj", std::string(points) + "o Same\nf 1 2 3\no Same\nf 1 2 3\n");
    require(repeated.mesh_sources[0].key == "index:0" && repeated.mesh_sources[1].key == "index:1" &&
                !repeated.meshes[0]->source_name_unique && !repeated.meshes[1]->source_name_unique,
            "Repeated object names must expose ambiguous identities for safe reimport handling.");
    auto continued = load(directory, "continued.obj", "\xEF\xBB\xBFv +0 0 0\r\nv 1e0 0 0\r\nv 0 1 0\r\nf 1 \\\n2 3 # trailing comment\n");
    require(continued.meshes[0]->indices.size() == 3, "OBJ UTF-8 BOM, CRLF, numeric exponents, and line continuations must parse.");
}

void material_cases(Path const& directory) {
    constexpr std::string_view points =
        "mtllib materials.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl Sample\nf 1/1 2/2 3/3\n";
    write(directory / "materials.mtl", "newmtl Sample\nKd 0.2\nTr 0.25\nPr 0.3\nNs 2\nPm 0.8\nNi 1.7\nPs 0.15\nPc 0.5\nPcr 0.4\nillum 7\n");
    auto        source = load(directory, "scalar.obj", points);
    auto const& material = *source.material_sources[0].surface;
    require(material.base_color.x == 0.2F && material.base_color.y == 0.2F && material.opacity == 0.75F && material.alpha_blend &&
                material.roughness == 0.3F && material.metallic == 0.8F && material.index_of_refraction == 1.7F &&
                material.sheen_color.x == 0.15F && material.coat == 0.5F && material.coat_roughness == 0.4F && material.transmission == 0,
            "MTL scalar/PBR factors must preserve explicit roughness precedence and keep dissolve separate from transmission.");
    require(std::ranges::any_of(source.diagnostics,
                                [](auto const& value) { return value.find("illum 7 is unsupported") != std::string::npos; }),
            "Unsupported illumination models must be clearly reported.");
    platform::RgbaImage const normal{1, 1, {128, 200, 240, 255}};
    auto const                encoded = platform::encode_texture_png(normal);
    std::ofstream             image(directory / "normal.png", std::ios::binary);
    image.write(reinterpret_cast<char const*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
    image.close();
    write(directory / "materials.mtl", "newmtl Sample\nnorm -bm 0.5 normal.png\nillum 0\n");
    source = load(directory, "normal.obj", points);
    auto const& normal_material = *source.material_sources[0].surface;
    auto const  normal_pixels = platform::decode_texture_image(normal_material.normal_texture.image->encoded);
    require(normal_pixels.pixels[0] == 128 && normal_pixels.pixels[1] == 55 && normal_pixels.pixels[2] == 240 &&
                normal_material.normal_scale == 0.5F && normal_material.unlit,
            "Normal-map green must follow OBJ UV-origin conversion and preserve scale/unlit authoring.");

    write(directory / "unused.bin", "Uninterpreted external sidecar");
    write(directory / "materials.mtl", "newmtl Sample\nKd 1\nrefl -type sphere unused.bin\nnewmtl Unused\nmap_Kd unused.bin\n");
    std::set<Path> files;
    static_cast<void>(assets::load_obj(directory / "normal.obj", [&](auto const& path, auto) { files.insert(path); }, true));
    require(files.contains(Path("unused.bin")) && files.size() == 3,
            "Managed source closure must retain unused map dependencies without claiming to decode unsupported shading roles.");
}

void malformed(Path const& directory) {
    constexpr std::string_view points = "v 0 0 0\nv 1 0 0\nv 0 1 0\n";
    rejected(directory, std::string(points) + "f 0 2 3\n", "index is zero");
    rejected(directory, std::string(points) + "f -4 2 3\n", "outside");
    rejected(directory, std::string(points) + "f 1/1 2/1 3/1\n", "outside");
    rejected(directory, std::string(points) + "f 1// 2 3\n", "v//vn");
    rejected(directory, std::string(points) + "f 1 1 3\n", "zero area");
    write(directory / "mixed.obj", std::string(points) + "f 1 1 3\nf 1 1 2 2\nf 1 2 3\n");
    auto const mixed = assets::load_obj(directory / "mixed.obj");
    require(mixed.meshes.size() == 1 && mixed.meshes.front()->indices.size() == 3 && !mixed.diagnostics.empty(),
            "Skip zero-area triangles with a diagnostic while preserving the valid faces.");
    rejected(directory, "v nan 0 0\n", "finite");
    rejected(directory, "v 1e100 0 0\n", "representable");
    rejected(directory, "v 1 2 3 0.5\n", "rational");
    rejected(directory, "v 1 2 3 1 0 0\n", "vertex colors");
    rejected(directory, "vn 0 0 0\n", "zero");
    rejected(directory, std::string(points) + "usemtl Missing\nf 1 2 3\n", "undefined material");
    rejected(directory, "mtllib missing.mtl\n" + std::string(points) + "f 1 2 3\n", "Could not open");
    rejected(directory, "mtllib C:/not-a-relative-file.mtl\n", "local relative");
    rejected(directory, "v 0 0 0\nv 2 2 0\nv 0 2 0\nv 2 0 0\nf 1 2 3 4\n", "self-intersects");
    rejected(directory, "v 0 0 0\nv 1 0 0\nv 1 1 1\nv 0 1 0\nf 1 2 3 4\n", "nonplanar");
    write(directory / "rounded.obj", "v 0 0 0\nv 1 0 0\nv 1 1 0.0001\nv 0 1 0\nvn 0 0 1\nf 1//1 2//1 3//1 4//1\n");
    auto const rounded = assets::load_obj(directory / "rounded.obj");
    require(rounded.meshes.front()->indices.size() == 6 && !rounded.diagnostics.empty(), "Preserve rounded quads with explicit normals.");
    rejected(directory, std::string(points) + "l 1 2\n", "lines, points");
    rejected(directory, std::string(points) + "mystery 1\nf 1 2 3\n", "Unsupported OBJ");
    rejected(directory, std::string(points) + "s -1\nf 1 2 3\n", "smoothing group");
    write(directory / "materials.mtl", "newmtl Sample\nKd 2 0 0\n");
    rejected(directory, "mtllib materials.mtl\n" + std::string(points) + "usemtl Sample\nf 1 2 3\n", "zero and one");
    write(directory / "materials.mtl", "newmtl Sample\nmap_Kd normal.png\n");
    rejected(directory, "mtllib materials.mtl\n" + std::string(points) + "usemtl Sample\nf 1 2 3\n", "without texture coordinates");
    write(directory / "materials.mtl", "newmtl Sample\nmap_Kd -s 1 1 2 normal.png\n");
    rejected(directory, "mtllib materials.mtl\n", "Three-dimensional");
    write(directory / "materials.mtl", "newmtl Sample\nmap_Kd -unknown 1 normal.png\n");
    rejected(directory, "mtllib materials.mtl\n", "Unsupported MTL texture option");
    write(directory / "materials.mtl", "newmtl Sample\nnewmtl Sample\n");
    rejected(directory, "mtllib materials.mtl\n", "unique");
    constexpr char nul_source[] = "v 0 0 0\0f 1 2 3";
    rejected(directory, std::string_view(nul_source, sizeof(nul_source) - 1), "NUL");
}

void missing_texture_recovery(Path const& directory) {
    auto const source = directory / "recover.obj";
    write(source, "mtllib recover.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl Sample\nf 1/1 2/2 3/3\n");
    write(directory / "recover.mtl", "newmtl Sample\nKd 0.4\nPr 0.7\nmap_Kd normal.png\nnorm absent.png\n");
    std::filesystem::remove_all(directory / "absent.png");
    bool missing = false;
    try {
        static_cast<void>(assets::load_obj(source));
    } catch (assets::MissingTextureDependency const&) {
        missing = true;
    }
    require(missing, "A missing OBJ image must retain strict import behavior and expose the typed recovery condition.");
    std::set<Path> files;
    auto const     recovered =
        assets::load_obj(source, [&](auto const& path, auto) { files.insert(path); }, true, {.allow_missing_textures = true});
    auto const& material = *recovered.material_sources[0].surface;
    require(std::ranges::any_of(recovered.material_sources,
                                [](auto const& member) { return member.missing_bindings == std::vector<std::string>{"normal_texture"}; }) &&
                std::ranges::find(recovered.missing_images, std::filesystem::path("absent.png")) != recovered.missing_images.end(),
            "OBJ recovery must distinguish unavailable inputs from authored clears.");
    require(recovered.import_options.allow_missing_textures && recovered.meshes.size() == 1 && recovered.images.size() == 1 &&
                material.base_color_texture.image && !material.normal_texture.image && material.base_color.x == 0.4F &&
                material.roughness == 0.7F && files.size() == 3 && !files.contains(Path("absent.png")) &&
                std::ranges::any_of(recovered.diagnostics,
                                    [](auto const& d) { return d.find("Imported without this texture") != std::string::npos; }),
            "OBJ recovery must keep valid textures/material factors and omit only absent image dependencies.");
    write(directory / "absent.png", "corrupt existing image");
    bool corrupt = false;
    try {
        static_cast<void>(assets::load_obj(source, {}, true, {.allow_missing_textures = true}));
    } catch (assets::MissingTextureDependency const&) {
        throw std::runtime_error("An existing corrupt OBJ image was misclassified as missing.");
    } catch (std::exception const&) {
        corrupt = true;
    }
    require(corrupt, "OBJ recovery must keep corrupt-image failures fatal.");
    write(source, "mtllib missing-required-library.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    bool library = false;
    try {
        static_cast<void>(assets::load_obj(source, {}, true, {.allow_missing_textures = true}));
    } catch (assets::MissingTextureDependency const&) {
        throw std::runtime_error("A missing MTL library was misclassified as an image.");
    } catch (std::exception const&) {
        library = true;
    }
    require(library, "Texture recovery must not suppress a missing required material library.");
}
} // namespace

TEST(AssetsObjImport, NormalReimportRechecksHemisphereOnTheSameBinding) {
    using namespace assets;
    test::TestDirectory temp;
    auto const          directory = std::filesystem::absolute(temp.path()).lexically_normal();
    auto const          source = directory / "test.obj";
    write(source, "mtllib test.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl Test\nf 1/1 2/2 3/3\n");
    write(directory / "test.mtl", "newmtl Test\nnorm normal.png\n");
    AssetDatabase  catalog;
    AssetId        scene, material, texture;
    TextureBinding first;
    for (unsigned z : {230U, 25U, 230U, 229U}) {
        platform::RgbaImage input{16, 16, {}};
        for (unsigned i = 0; i < 256; ++i)
            input.pixels.insert(input.pixels.end(), {204, 128, static_cast<std::uint8_t>(z), 255});
        auto const png = platform::encode_texture_png(input);
        write(directory / "normal.png", {reinterpret_cast<char const*>(png.data()), png.size()});
        auto const  result = apply_native_import(catalog, read_native_import(source, AssetKind::Scene), {.existing = scene});
        auto const* native = catalog.find(source, "material:name:Test");
        auto const* derived = catalog.find(source, "texture:derived:Test:Normal");
        ASSERT_TRUE(native && derived);
        auto const binding = catalog.resolve_material(native->id).normal_texture;
        ASSERT_TRUE(binding.image);
        if (!scene) {
            scene = result.asset;
            material = native->id;
            texture = derived->id;
            first = binding;
        }
        EXPECT_EQ(result.asset, scene);
        EXPECT_EQ(native->id, material);
        EXPECT_EQ(derived->id, texture);
        EXPECT_EQ(binding.compression, z < 128 ? TextureCompression::None : TextureCompression::BC5);
        EXPECT_EQ(platform::decode_texture_image(binding.image->bytes()).pixels.at(2), z);
        if (z == 230 && binding.image == first.image) {
            // With green reflected, (153,-1,205) is closer to the odd
            // BC7 endpoint (155,-1,207) than reconstructed BC5 XY.
            auto comparison = *derived->get<Texture2DAsset>();
            set_texture_compression(comparison, "normal_error");
            ASSERT_TRUE(comparison.normal_selection);
            EXPECT_NEAR(comparison.normal_selection->bc5.worst_degrees, .134723, .0001);
            EXPECT_NEAR(comparison.normal_selection->bc7.worst_degrees, .090111, .0001);
            EXPECT_EQ(comparison.compression, TextureCompression::BC7);
        }
        EXPECT_EQ(first.compression, TextureCompression::BC5);
        EXPECT_EQ(platform::decode_texture_image(first.image->bytes()).pixels.at(2), 230U);
    }
    // Reimport must carry the budget, not the previously resolved codec.
    auto measured = *catalog.find(texture)->get<Texture2DAsset>();
    set_texture_compression(measured, "normal_error");
    set_normal_error_limit(measured, 3.5);
    ASSERT_TRUE(measured.normal_selection);
    // Reducing blue by one changes the winning codec at equal payload.
    EXPECT_NEAR(measured.normal_selection->bc5.worst_degrees, .134908, .0001);
    EXPECT_NEAR(measured.normal_selection->bc7.worst_degrees, .358291, .0001);
    ASSERT_EQ(measured.compression, TextureCompression::BC5);
    catalog.replace(texture, measured);
    for (unsigned size : {16U, 15U}) {
        platform::RgbaImage next{size, size, {}};
        for (unsigned i = 0; i < size * size; ++i) {
            next.pixels.insert(next.pixels.end(), {204, 128, 25, 255});
        }
        auto const png = platform::encode_texture_png(next);
        write(directory / "normal.png", {reinterpret_cast<char const*>(png.data()), png.size()});
        NativeImportProposal proposal{};
        proposal.source = read_native_import(source, AssetKind::Scene);
        proposal.options.existing = scene;
        auto draft = catalog;
        prepare_native_import(draft, proposal);
        ASSERT_FALSE(proposal.review.blocked());
        // The OBJ also owns the unconverted source image. Check the reflected normal bound to this material.
        auto const row = std::ranges::find(proposal.review.rows, "compression:map:texture:derived:Test:Normal", &ImportReviewRow::key);
        ASSERT_NE(row, proposal.review.rows.end());
        EXPECT_EQ(row->selected, size == 16 ? "normal_error" : "automatic");
        if (size == 15) {
            EXPECT_TRUE(row->warning);
            EXPECT_TRUE(row->detail.contains("Switched to Auto"));
            EXPECT_TRUE(row->detail.contains("Dimensions"));
        }
        accept_native_import(draft, proposal);
        if (size == 15) {
            EXPECT_TRUE(
                std::ranges::any_of(proposal.result.diagnostics, [](auto const& line) { return line.contains("Switched to Auto"); }));
        }
        catalog = std::move(draft);
        ASSERT_TRUE(catalog.find(texture));
        auto const& updated = *catalog.find(texture)->get<Texture2DAsset>();
        if (size == 16) {
            ASSERT_TRUE(updated.normal_selection);
            EXPECT_EQ(updated.normal_selection->limit_degrees, 3.5);
            EXPECT_TRUE(updated.normal_selection->negative_source);
            EXPECT_EQ(updated.compression, TextureCompression::BC7);
        } else {
            EXPECT_FALSE(updated.normal_selection);
            EXPECT_EQ(updated.compression, TextureCompression::None);
        }
        auto const binding = catalog.resolve_material(material).normal_texture;
        EXPECT_EQ(binding.image, updated.image);
        EXPECT_EQ(binding.compression, updated.compression);
        EXPECT_EQ(platform::decode_texture_image(first.image->bytes()).pixels.at(2), 230U);
    }
}

TEST(AssetsObjImport, IndependentPackedChannels) {
    test::TestDirectory        temp;
    auto const                 directory = std::filesystem::absolute(temp.path()).lexically_normal();
    constexpr std::string_view geometry =
        "mtllib test.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl Test\nf 1/1 2/2 3/3\n";
    auto store = [&](char const* file, unsigned a, unsigned b, unsigned height = 1) {
        std::array const    row{static_cast<std::uint8_t>(a), std::uint8_t{9}, std::uint8_t{7}, std::uint8_t{255},
                                static_cast<std::uint8_t>(b), std::uint8_t{7}, std::uint8_t{9}, std::uint8_t{255}};
        platform::RgbaImage input{2, height, {}};
        for (unsigned y = 0; y < height; ++y)
            input.pixels.insert(input.pixels.end(), row.begin(), row.end());
        auto const png = platform::encode_texture_png(input);
        write(directory / file, {reinterpret_cast<char const*>(png.data()), png.size()});
    };
    store("r.png", 51, 204);
    store("m.png", 102, 153);
    assets::AssetDatabase catalog;
    assets::AssetId       scene_id;
    assets::AssetId       material_id;
    assets::AssetId       roughness_id;
    assets::AssetId       metallic_id;
    auto                  publish = [&](assets::NativeImportSource imported) {
        assets::NativeImportProposal proposal{};
        proposal.source = std::move(imported);
        proposal.options.existing = scene_id;
        auto draft = catalog;
        assets::prepare_native_import(draft, proposal);
        for (auto const& row : proposal.review.rows)
            ASSERT_FALSE(row.blocking) << row.key << " " << row.detail;
        assets::accept_native_import(draft, proposal);
        catalog = std::move(draft);
        ASSERT_TRUE(proposal.result.asset);
        EXPECT_FALSE(proposal.result.replace_hierarchy);
        if (scene_id)
            EXPECT_EQ(proposal.result.asset, scene_id);
        scene_id = proposal.result.asset;
    };
    auto check = [&](unsigned rough, unsigned metal, unsigned height = 1, unsigned metal_height = 1) {
        write(directory / "test.mtl", "newmtl Test\nPr 1\nPm 0.5\nmap_Pr -imfchan r r.png\nmap_Pm -imfchan r m.png\n");
        auto const source = directory / "test.obj";
        write(source, geometry);
        auto        imported = assets::read_native_import(source, assets::AssetKind::Scene);
        auto const& scene = std::get<assets::ModelSource>(imported.payload);
        auto const& m = *scene.material_sources.at(0).surface;
        EXPECT_EQ(m.roughness, 1.F);
        EXPECT_EQ(m.metallic, .5F);
        auto const map = m.metallic_roughness_texture.image;
        ASSERT_TRUE(map);
        auto const packed = platform::decode_texture_image(map->bytes());
        ASSERT_EQ(packed.pixels.size(), 8U * height);
        EXPECT_EQ(packed.pixels[1], rough);
        bool const split = height != metal_height;
        EXPECT_EQ(packed.pixels[2], split ? 255U : metal);
        EXPECT_EQ(packed.pixels[5], 204U);
        EXPECT_EQ(packed.pixels[6], split ? 255U : 153U);
        auto const check_secondary = [&](assets::SurfaceMaterial const& surface) {
            ASSERT_EQ(bool(surface.metallic_texture.image), split);
            if (!split)
                return;
            auto const secondary = platform::decode_texture_image(surface.metallic_texture.image->bytes());
            ASSERT_EQ(secondary.pixels.size(), 8U * metal_height);
            EXPECT_EQ(secondary.height, metal_height);
            EXPECT_EQ(secondary.pixels[1], 255U);
            EXPECT_EQ(secondary.pixels[2], metal);
            EXPECT_EQ(secondary.pixels[6], 153U);
        };
        check_secondary(m);
        ASSERT_TRUE(scene.material_sources.at(0).metallic_roughness);
        auto const fingerprint = imported.fingerprint;
        ASSERT_NO_FATAL_FAILURE(publish(std::move(imported)));
        auto const* native = catalog.find(source, "material:name:Test");
        ASSERT_NE(native, nullptr);
        auto const* roughness = catalog.find(source, "texture:path:r.png");
        auto const* metallic = catalog.find(source, "texture:path:m.png");
        ASSERT_NE(roughness, nullptr);
        ASSERT_NE(metallic, nullptr);
        ASSERT_TRUE(roughness->import_provenance);
        ASSERT_TRUE(metallic->import_provenance);
        EXPECT_EQ(roughness->import_provenance->fingerprint, fingerprint);
        EXPECT_EQ(metallic->import_provenance->fingerprint, fingerprint);
        if (material_id) {
            EXPECT_EQ(native->id, material_id);
            EXPECT_EQ(roughness->id, roughness_id);
            EXPECT_EQ(metallic->id, metallic_id);
        }
        material_id = native->id;
        roughness_id = roughness->id;
        metallic_id = metallic->id;
        auto const resolved = catalog.resolve_material(material_id);
        ASSERT_TRUE(resolved.metallic_roughness_texture.image);
        auto const output = platform::decode_texture_image(resolved.metallic_roughness_texture.image->bytes());
        EXPECT_EQ(output.height, height);
        EXPECT_EQ(output.pixels, packed.pixels);
        check_secondary(resolved);
    };
    check(51, 102);
    store("m.png", 17, 153);
    check(51, 17);
    store("r.png", 89, 204, 2);
    store("m.png", 122, 153, 2);
    check(89, 122, 2, 2);
    store("r.png", 44, 204, 3);
    check(44, 122, 3, 2);
    store("r.png", 89, 204, 2);
    check(89, 122, 2, 2);
    // A product format edit cannot own the source channels or its mapping.
    auto const binding_for_paint = [&] {
        auto const authored = catalog.resolve_authored_material(material_id);
        auto const found =
            std::ranges::find_if(authored.textures, [](auto const& binding) { return binding.metallic_roughness.has_value(); });
        require(found != authored.textures.end(), "Expected a source channel recipe");
        return *found;
    };
    auto local = binding_for_paint();
    local.metallic_roughness->compression = assets::TextureCompression::None;
    catalog.set_material_texture(material_id, "metallic_roughness_texture", local);
    for (auto option : {"-clamp on", "-o 0.5 0"}) {
        write(directory / "test.mtl", std::string{"newmtl Test\nmap_Pr r.png\nmap_Pm "} + option + " m.png\n");
        auto        weighted = assets::read_native_import(directory / "test.obj", assets::AssetKind::Scene);
        auto const& surface = *std::get<assets::ModelSource>(weighted.payload).material_sources.at(0).surface;
        ASSERT_TRUE(surface.metallic_texture.image);
        // Rec. 709 luminance of (89,9,7) and (122,9,7), rounded to UNORM8.
        EXPECT_EQ(platform::decode_texture_image(surface.metallic_roughness_texture.image->bytes()).pixels.at(1), 26);
        EXPECT_EQ(platform::decode_texture_image(surface.metallic_texture.image->bytes()).pixels.at(2), 33);
        write(directory / "test.mtl", std::string{"newmtl Test\nmap_Pr -imfchan r r.png\nmap_Pm -imfchan b "} + option + " r.png\n");
        auto        imported = assets::read_native_import(directory / "test.obj", assets::AssetKind::Scene);
        auto const& recipe = std::get<assets::ModelSource>(imported.payload).material_sources.at(0).metallic_roughness;
        ASSERT_TRUE(recipe && recipe->metallic_mapping);
        EXPECT_EQ(recipe->primary.image, recipe->metallic);
        ASSERT_NO_FATAL_FAILURE(publish(std::move(imported)));
        auto const resolved = catalog.resolve_material(material_id);
        EXPECT_EQ(binding_for_paint().metallic_roughness->compression, assets::TextureCompression::None);
        ASSERT_TRUE(resolved.metallic_texture.image);
        EXPECT_EQ(platform::decode_texture_image(resolved.metallic_texture.image->bytes()).pixels.at(2), 7U);
        if (std::string_view(option) == "-clamp on")
            EXPECT_EQ(resolved.metallic_texture.address_u, assets::TextureAddress::Clamp);
        else
            EXPECT_EQ(resolved.metallic_texture.texcoord, 1U);
    }
    // A real competing channel edit still requires an explicit decision.
    local = binding_for_paint();
    local.metallic_roughness->channels.metallic = assets::RoughnessChannel::Green;
    catalog.set_material_texture(material_id, "metallic_roughness_texture", local);
    write(directory / "test.mtl", "newmtl Test\nmap_Pr -imfchan r r.png\nmap_Pm -imfchan r m.png\n");
    assets::NativeImportProposal conflict{};
    conflict.source = assets::read_native_import(directory / "test.obj", assets::AssetKind::Scene);
    conflict.options.existing = scene_id;
    auto draft = catalog;
    assets::prepare_native_import(draft, conflict);
    constexpr auto key = "field:material:name:Test:metallic_roughness_texture.metallic_roughness";
    ASSERT_TRUE(std::ranges::any_of(conflict.review.rows, [&](auto const& row) { return row.key == key && row.blocking; }));
    conflict.decisions[key] = "source";
    draft = catalog;
    assets::prepare_native_import(draft, conflict);
    ASSERT_FALSE(conflict.review.blocked());
    assets::accept_native_import(draft, conflict);
    catalog = std::move(draft);
    auto const accepted = binding_for_paint();
    EXPECT_EQ(accepted.metallic_roughness->channels.metallic, assets::RoughnessChannel::Red);
    EXPECT_EQ(accepted.metallic_roughness->compression, assets::TextureCompression::None);
}

TEST(AssetsObjImport, Contracts) {
    tajs::test::TestDirectory temp;
    auto const                directory = std::filesystem::absolute(temp.path()).lexically_normal();
    std::filesystem::create_directories(directory);
    fixture(std::filesystem::absolute(tajs::test::fixtures() / "obj"));
    geometry_cases(directory);
    material_cases(directory);
    malformed(directory);
    missing_texture_recovery(directory);
}
