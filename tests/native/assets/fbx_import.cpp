#include "tests/support/environment.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/canonical_mesh_codec.h"
#include <sstream>
#include "tests/support/fixture_text.h"
#include "engine/assets/fbx.h"
#include "engine/assets/native_import.h"
#include "engine/platform/image.h"
#include "thirdparty/ufbx/ufbx.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <functional>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;
using Path = std::filesystem::path;
using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4X4;

using tajs::test::require;

bool near_value(float a, float b, float tolerance = 0.0001F) { return std::abs(a - b) <= tolerance; }

std::string read(Path const& path) {
    std::ifstream input(path, std::ios::binary);
    require(static_cast<bool>(input), "Could not open an FBX test source.");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void write(Path const& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
    require(static_cast<bool>(output), "Could not write an FBX test source.");
}

void replace(std::string& text, std::string_view from, std::string_view to) {
    auto const index = text.find(from);
    require(index != std::string::npos, "An FBX fixture replacement target was absent.");
    text.replace(index, from.size(), to);
}

void replace_all(std::string& text, std::string_view from, std::string_view to) {
    for (std::size_t offset = 0; (offset = text.find(from, offset)) != std::string::npos; offset += to.size()) {
        text.replace(offset, from.size(), to);
    }
}

assets::ModelSource load(Path const& directory, std::string_view text) {
    write(directory / "Workshop.fbx", text);
    return assets::load_fbx(directory / "Workshop.fbx");
}

void rejected(Path const& directory, std::string text, std::string_view expected) {
    try {
        static_cast<void>(load(directory, text));
    } catch (std::exception const& error) {
        require(std::string_view(error.what()).find(expected) != std::string_view::npos,
                std::string("FBX rejection must explain the failed contract: ") + error.what());
        return;
    }
    throw std::runtime_error("An invalid or unsupported FBX source was silently accepted.");
}

double dot(XMFLOAT3 a, XMFLOAT3 b) { return double(a.x) * b.x + double(a.y) * b.y + double(a.z) * b.z; }

void frames(assets::ModelSource const& source) {
    for (auto const& mesh : source.meshes) {
        require(!mesh->vertices.empty() && mesh->indices.size() % 3 == 0, "FBX primitives must contain complete indexed triangles.");
        for (auto const& vertex : mesh->vertices) {
            XMFLOAT3 const tangent{vertex.tangent.x, vertex.tangent.y, vertex.tangent.z};
            require(std::abs(dot(vertex.normal, vertex.normal) - 1) < 0.0001 && std::abs(dot(tangent, tangent) - 1) < 0.0001 &&
                        std::abs(dot(vertex.normal, tangent)) < 0.0001 && std::abs(vertex.tangent.w) == 1,
                    "FBX normals and tangents must form finite orthonormal frames with signed handedness.");
        }
        require(std::ranges::all_of(mesh->indices, [&](auto i) { return i < mesh->vertices.size(); }),
                "FBX indices must reference native vertices.");
    }
}

XMFLOAT4X4 multiply(XMFLOAT4X4 const& a, XMFLOAT4X4 const& b) {
    XMFLOAT4X4 result{};
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 4; ++c) {
            for (unsigned k = 0; k < 4; ++k) {
                result.m[r][c] += a.m[r][k] * b.m[k][c];
            }
        }
    }
    return result;
}

std::size_t node(assets::ModelSource const& source, std::string_view name) {
    auto const found = std::ranges::find(source.nodes, name, &assets::ModelNode::name);
    require(found != source.nodes.end(), "An expected FBX hierarchy node is missing.");
    return static_cast<std::size_t>(found - source.nodes.begin());
}

assets::SurfaceMaterial const& material(assets::ModelSource const& source, std::string_view name) {
    auto const found = std::ranges::find(source.material_sources, name, &assets::ModelMaterialSource::name);
    require(found != source.material_sources.end(), "An expected FBX material is missing.");
    return *found->surface;
}

void fixture(Path const& directory) {
    std::set<Path> files;
    auto const     source = assets::load_fbx(
        directory / "Workshop.fbx",
        [&](auto const& path, auto bytes) {
            require(!path.has_root_path() && !bytes.empty() && files.insert(path).second,
                    "FBX observers must receive each source-relative dependency exactly once.");
        },
        true);
    require(source.format == assets::ModelFormat::Fbx && source.mesh_sources.size() == 1 && source.meshes.size() == 2 &&
                source.nodes.size() == 5 && source.instances.size() == 4 && source.images.size() == 1 && files.size() == 2,
            "Static FBX must retain hierarchy, shared geometry instances, material sections, and complete image dependencies.");
    require(source.mesh_sources[0].key == "name:Panel" && source.mesh_sources[0].primitives == std::vector<std::size_t>{0, 1} &&
                source.material_sources[0].key == "name:Painted" && source.material_sources[1].key == "name:Clay",
            "Unique FBX source names must provide stable native mesh/material identities.");
    auto const& definition = source.mesh_sources.front().canonical;
    require(definition && definition->indexed.size() == 2, "FBX needs independent rebuild inputs per material section.");
    std::ostringstream bytes(std::ios::binary);
    assets::write_canonical_mesh_bulk(bytes, *definition);
    std::istringstream input(bytes.str(), std::ios::binary);
    auto               restored = std::make_shared<assets::CanonicalMesh>(assets::read_canonical_mesh_bulk(input, bytes.str().size()));
    require(assets::mesh_element_counts(*restored).points == 4 && assets::build_mesh_edges(*restored).size() == 5,
            "The two FBX sections share the diagonal between control points 0 and 2.");
    require(assets::canonical_triangle(*restored, 1, 0).corners == std::array{3U, 5U, 4U},
            "FBX reflection reverses triangle order while keeping polygon corner identity.");
    assets::StaticMeshAsset asset;
    asset.canonical = restored;
    for (auto const& shape : source.meshes) {
        asset.primitives.push_back({.mesh = shape});
    }
    assets::verify_mesh_derivation(asset);
    auto changed = std::make_shared<assets::MeshAsset>(*source.meshes[0]);
    changed->vertices[0].tangent.w *= -1;
    asset.primitives[0].mesh = changed;
    EXPECT_THROW(assets::verify_mesh_derivation(asset), std::invalid_argument);
    auto const& painted = material(source, "Painted");
    auto const& clay = material(source, "Clay");
    require(painted.opacity == 0.75F && painted.alpha_blend && painted.transmission == 0 && painted.roughness == 0.25F &&
                painted.specular_factor == 0.6F && clay.specular_factor == 0 && painted.base_color_texture.image &&
                painted.base_color_texture.address_u == assets::TextureAddress::Clamp &&
                painted.base_color_texture.address_v == assets::TextureAddress::Repeat,
            "Phong/Lambert factors, independent opacity, and texture addressing must map explicitly to native materials.");
    auto const image = platform::decode_texture_image(painted.base_color_texture.image->encoded);
    require(image.width == 2 && image.height == 2 && image.pixels[0] == 255 && image.pixels[1] == 40,
            "FBX file textures must preserve decoded source color pixels.");
    std::vector<XMFLOAT4X4> worlds;
    for (auto const& item : source.nodes) {
        require(!item.parent || *item.parent < worlds.size(), "FBX nodes must be in parent-before-child document order.");
        worlds.push_back(item.parent ? multiply(item.transform, worlds[*item.parent]) : item.transform);
    }
    auto const& pivot = worlds[node(source, "Pivoted Panel")];
    auto const& geometry = worlds[node(source, "Pivoted Panel Geometry")];
    auto const& child = worlds[node(source, "Child Marker")];
    require(near_value(pivot.m[3][0], 2) && near_value(pivot.m[3][1], 1) && near_value(geometry.m[3][2], -0.5F) &&
                near_value(child.m[3][0], 2) && near_value(child.m[3][1], 1) && near_value(child.m[3][2], -0.25F) &&
                near_value(pivot.m[0][1], 1) && near_value(pivot.m[1][0], -1),
            "FBX centimeters, handedness, rotation pivots, and geometry-only transforms must preserve child world positions.");
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 4; ++c) {
            require(near_value(source.instances[0].transform.m[r][c], geometry.m[r][c]),
                    "Flat renderer instances and authored FBX hierarchy must produce identical world transforms.");
        }
    }
    require(source.meshes[0]->max.x == 1 && source.meshes[0]->max.y == 1 && source.meshes[0]->vertices[0].normal.z == -1 &&
                source.meshes[0]->texcoord_mask == 1,
            "FBX source vertices and normals must normalize to left-handed Y-up meters with valid UVs.");
    require(source.animation && source.animation->clips.size() == 1 && source.animation->clips[0].name == "Unused take" &&
                source.nodes[node(source, "Pivoted Panel")].animation_node.has_value() &&
                source.nodes[node(source, "Pivoted Panel Geometry")].animation_node.has_value(),
            "FBX takes and geometry-child animation bindings must survive staging, including a rest-only take.");
    frames(source);
}

void geometry_and_identity(Path const& directory, std::string const& original) {
    auto left = original;
    replace(left, "\"FrontAxisSign\", \"int\", \"Integer\", \"\", 1", "\"FrontAxisSign\", \"int\", \"Integer\", \"\", -1");
    auto source = load(directory, left);
    require(near_value(source.nodes[node(source, "Pivoted Panel Geometry")].transform.m[3][2], 0.5F) &&
                source.meshes[0]->vertices[0].normal.z == 1 && source.meshes[0]->max.x == 1,
            "Already left-handed FBX must not acquire an unintended reflection on a different axis.");
    frames(source);
    auto       missing = original;
    auto const begin = missing.find("        LayerElementNormal: 0 {");
    auto const end = missing.find("        LayerElementUV: 0 {", begin);
    missing.erase(begin, end - begin);
    replace(missing, "            LayerElement: { Type: \"LayerElementNormal\" TypedIndex: 0 }\n", "");
    source = load(directory, missing);
    frames(source);
    require(near_value(source.meshes[0]->vertices[0].normal.z, -1), "FBX missing normals must be generated from the reflected surface.");

    auto reordered = original;
    replace(reordered, "a: 0,1,-3,0,2,-4", "a: 0,2,-4,0,1,-3");
    replace(reordered, "a: 0,1,2,0,2,3", "a: 0,2,3,0,1,2");
    replace(reordered, "                a: 0,1\n", "                a: 1,0\n");
    source = load(directory, reordered);
    require(source.mesh_sources[0].key == "name:Panel" && source.material_sources[0].key == "name:Clay" &&
                source.material_sources[1].key == "name:Painted",
            "A reordered source material section list must preserve mesh and material identities independently of array positions.");

    auto variant = original;
    replace(variant, "    C: \"OO\",301,203\n    C: \"OO\",302,203", "    C: \"OO\",302,203\n    C: \"OO\",301,203");
    source = load(directory, variant);
    require(source.mesh_sources.size() == 2 && source.meshes.size() == 4 && source.instances.size() == 4 &&
                source.mesh_sources[0].key != source.mesh_sources[1].key &&
                source.material_sources[0].key != source.material_sources[2].key,
            "FBX instances with distinct material bindings must never share the wrong mesh defaults.");
    auto repeated = original;
    replace(repeated, "Material::Clay", "Material::Painted");
    source = load(directory, repeated);
    require(source.material_sources[0].key == "id:301" && source.material_sources[1].key == "id:302",
            "Repeated FBX names must retain source object IDs instead of pretending names are unique.");
}

std::string base64(std::string_view bytes) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string                result;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        auto const a = static_cast<unsigned char>(bytes[i]);
        auto const b = i + 1 < bytes.size() ? static_cast<unsigned char>(bytes[i + 1]) : 0U;
        auto const c = i + 2 < bytes.size() ? static_cast<unsigned char>(bytes[i + 2]) : 0U;
        result += alphabet[a >> 2U];
        result += alphabet[((a & 3U) << 4U) | (b >> 4U)];
        result += i + 1 < bytes.size() ? alphabet[((b & 15U) << 2U) | (c >> 6U)] : '=';
        result += i + 2 < bytes.size() ? alphabet[c & 63U] : '=';
    }
    return result;
}

void images_and_pbr(Path const& directory, std::string const& original) {
    auto embedded = original;
    replace(embedded, "        Type: \"Clip\"",
            "        Type: \"Clip\"\n        Content: , \"" + base64(read(directory / "Textures/Colors.tga")) + "\"");
    replace_all(embedded, "Textures/Colors.tga", "Absent/Embedded.tga");
    write(directory / "Workshop.fbx", embedded);
    unsigned files = 0;
    auto     source = assets::load_fbx(directory / "Workshop.fbx", [&](auto const&, auto) { ++files; }, true);
    require(files == 1 && source.images.size() == 1 && material(source, "Painted").base_color_texture.image,
            "Embedded FBX textures must be retained without requiring the unavailable external filename.");

    auto nearby = original;
    replace_all(nearby, "Textures/Colors.tga", "Unavailable/Colors.tga");
    source = load(directory, nearby);
    require(std::ranges::any_of(source.diagnostics,
                                [](auto const& d) { return d.find("nearby file Textures/Colors.tga") != std::string::npos; }),
            "Recovering an unavailable exporter path from one nearby file must be deterministic and reported.");

    std::string dds(144, '\0');
    auto const  put = [&](std::size_t offset, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) {
            dds[offset + i] = static_cast<char>(value >> (i * 8U));
        }
    };
    dds.replace(0, 4, "DDS ");
    put(4, 124);
    put(8, 0x1007);
    put(12, 4);
    put(16, 4);
    put(76, 32);
    put(80, 4);
    put(108, 0x1000);
    dds.replace(84, 4, "ATI2");
    dds[128] = static_cast<char>(128);
    dds[129] = static_cast<char>(128);
    dds[136] = static_cast<char>(192);
    dds[137] = static_cast<char>(192);
    write(directory / "Textures/Normal.dds", dds);
    auto normal = original;
    replace_all(normal, "Textures/Colors.tga", "Textures/Normal.dds");
    replace(normal, "C: \"OP\",401,301,\"DiffuseColor\"", "C: \"OP\",401,301,\"NormalMap\"");
    source = load(directory, normal);
    auto const generic = platform::decode_texture_image(source.images[0].image->encoded);
    auto const converted = platform::decode_texture_image(material(source, "Painted").normal_texture.image->encoded);
    require(generic.pixels[0] == 128 && generic.pixels[1] == 192 && generic.pixels[2] == 0 && converted.pixels[0] == 128 &&
                converted.pixels[1] == 63 && converted.pixels[2] >= 237 && converted.pixels[2] <= 238,
            "BC5 source RG data must remain untouched while only the normal role flips green and reconstructs positive Z.");

    auto pbr = original;
    replace(pbr, "ShadingModel: \"phong\"", "ShadingModel: \"unknown\"");
    replace(pbr, "            P: \"DiffuseColor\"",
            "            P: \"3dsMax|ClassIDa\", \"int\", \"Integer\", \"\", " + std::to_string(0xd00f1e00U) +
                "\n            P: \"3dsMax|ClassIDb\", \"int\", \"Integer\", \"\", " + std::to_string(0xbe77e500U) +
                "\n            P: \"3dsMax|main|baseColor\", \"Color\", \"\", \"A\", 0.2,0.3,0.4"
                "\n            P: \"3dsMax|main|roughness\", \"Number\", \"\", \"A\", 0.3"
                "\n            P: \"3dsMax|main|metalness\", \"Number\", \"\", \"A\", 0.7"
                "\n            P: \"3dsMax|main|opacity\", \"Number\", \"\", \"A\", 0.6"
                "\n            P: \"DiffuseColor\"");
    replace(pbr, "C: \"OP\",401,301,\"DiffuseColor\"", "C: \"OP\",401,301,\"3dsMax|main|roughness_map\"");
    source = load(directory, pbr);
    auto const& surface = material(source, "Painted");
    require(surface.base_color.x == 0.2F && surface.base_color.z == 0.4F && surface.roughness == 0.3F && surface.metallic == 0.7F &&
                surface.opacity == 0.6F && surface.alpha_blend && surface.transmission == 0 && surface.metallic_roughness_texture.image,
            "Recognized FBX PBR shaders must retain authored factors and map textures through the native material schema.");
    auto packed = platform::decode_texture_image(surface.metallic_roughness_texture.image->encoded);
    require(packed.pixels[1] == 255 && packed.pixels[5] == 20 && packed.pixels[2] == 255,
            "Separate FBX roughness images must populate the native green channel without tinting metalness.");
    assets::AssetDatabase catalog;
    auto const            imported = assets::import_model_assets(catalog, directory / "Workshop.fbx", source);
    require(!imported.empty(), "The FBX fixture must import into the native catalog.");
    auto const* native = catalog.find(directory / "Workshop.fbx", "material:name:Painted");
    require(native != nullptr, "The FBX material must retain its source identity when imported.");
    constexpr auto slot = static_cast<std::size_t>(assets::MaterialProperty::MetallicRoughnessTexture) -
                          static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture);
    auto const&    binding = native->get<assets::MaterialAsset>()->textures[slot];
    require(binding.metallic_roughness && binding.metallic_roughness->channels.roughness == assets::RoughnessChannel::Red,
            "Native FBX roughness must retain the selected channel expression.");
    auto const* input = catalog.find(binding.texture);
    require(input && input->source_key == "texture:path:Textures/Colors.tga" &&
                input->get<assets::Texture2DAsset>()->group == assets::TextureGroup::Preserve,
            "The expression must reference the retained source image in the catalog.");
    auto const resolved = catalog.resolve_material(native->id);
    require(resolved.metallic_roughness_texture.image &&
                platform::decode_texture_image(resolved.metallic_roughness_texture.image->bytes()).pixels == packed.pixels,
            "The native material resolver must cook the same pixels as the FBX source adapter.");

    replace(pbr, "    Video: 501", R"(    Texture: 402, "Texture::Metal", "" {
        Type: "TextureVideoClip"
        Version: 202
        FileName: "Textures/Colors.tga"
        RelativeFilename: "Textures/Colors.tga"
        Properties70: { P: "UVSet", "KString", "", "", "UVMap" }
    }
    Video: 501)");
    replace(pbr, "    C: \"OO\",501,401",
            "    C: \"OO\",501,401\n    C: \"OO\",501,402\n    C: \"OP\",402,301,\"3dsMax|main|metalness_map\"");
    source = load(directory, pbr);
    auto const& split = material(source, "Painted");
    require(split.metallic_roughness_texture.address_u == assets::TextureAddress::Clamp &&
                split.metallic_texture.address_u == assets::TextureAddress::Repeat && split.metallic_texture.image &&
                platform::decode_texture_image(split.metallic_texture.image->bytes()).pixels.at(6) == 20,
            "FBX must retain independent addressing when roughness and metalness reference the same image.");
}

void malformed(Path const& directory, std::string const& original) {
    rejected(directory, "not an FBX file", "Could not parse FBX");
    auto broken = original;
    replace(broken, "a: 0,1,-3,0,2,-4", "a: 0,99,-3,0,2,-4");
    rejected(directory, broken, "Could not parse FBX");
    broken = original;
    replace(broken, "\"\", \"UVMap\"", "\"\", \"MissingUV\"");
    auto const aliased = load(directory, broken);
    require(material(aliased, "Painted").base_color_texture.image && aliased.meshes[0]->texcoord_mask == 1 &&
                std::ranges::any_of(aliased.diagnostics, [](auto const& message) { return message.contains("only UV set"); }),
            "FBX missing named UV references must retain the sole usable mapping and report the substitution.");
    auto const begin = broken.find("        LayerElementUV: 0 {");
    broken.erase(begin, broken.find("        LayerElementMaterial: 0 {", begin) - begin);
    replace(broken, "            LayerElement: { Type: \"LayerElementUV\" TypedIndex: 0 }\n", "");
    auto const unmapped = load(directory, broken);
    require(!material(unmapped, "Painted").base_color_texture.image && unmapped.meshes[0]->texcoord_mask == 0 &&
                std::ranges::any_of(unmapped.diagnostics, [](auto const& message) { return message.contains("Omitted affected texture"); }),
            "FBX geometry without UVs must keep material factors and omit unusable texture bindings.");
    broken = original;
    replace_all(broken, "Textures/Colors.tga", "Textures/Absent.tga");
    rejected(directory, broken, "dependency is missing");
    broken = original;
    replace(broken, "0,0,0,100,0,0,100,100,0,0,100,0", "0,0,0,0,0,0,100,100,0,0,100,0");
    auto const partial = load(directory, broken);
    frames(partial);
    require(partial.meshes.size() == 1 && partial.meshes[0]->indices.size() == 3 && partial.instances.size() == 2 &&
                partial.material_sources[0].name == "Clay" &&
                std::ranges::any_of(partial.diagnostics, [](auto const& message) { return message.contains("Skipped 1 degenerate FBX"); }),
            "A collapsed material section must preserve the other section and both instances, with one diagnostic.");
    replace(broken, "0,0,0,0,0,0,100,100,0,0,100,0", "0,0,0,0,0,0,0,0,0,0,100,0");
    rejected(directory, broken, "no polygon meshes");
    broken = original;
    replace(broken, "a: 0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1", "a: 0,0,0,0,0,0,0,0,0,1,0,0,1,0,0,1,0,0");
    replace(broken, "a: 0,0,1,0,1,1,0,1", "a: 0,0,0,0,0,0,0,0");
    auto const repaired = load(directory, broken);
    frames(repaired);
    require(repaired.meshes[0]->vertices[0].normal.z == -1 &&
                std::ranges::any_of(repaired.diagnostics, [](auto const& message) { return message.contains("Replaced 3 invalid FBX"); }),
            "Invalid FBX corner normals must use reflected face normals and report repairs.");
    broken = original;
    replace(broken, "            P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\", 100,0,0",
            "            P: \"Lcl Scaling\", \"Lcl Scaling\", \"\", \"A\", 0,1,1");
    auto const collapsed = load(directory, broken);
    require(collapsed.nodes[node(collapsed, "Assembly")].transform._11 == 0 && collapsed.animation &&
                collapsed.animation->nodes[*collapsed.nodes[node(collapsed, "Assembly")].animation_node].scale.x == 0,
            "Legal zero-scale FBX poses must retain exact authored collapse, including the animation rest state.");
    broken = original;
    replace(broken, "\"TransparencyFactor\", \"Number\", \"\", \"A\", 0.25", "\"TransparencyFactor\", \"Number\", \"\", \"A\", 2");
    rejected(directory, broken, "[0, 1]");
}

void missing_texture_recovery(Path const& directory, std::string const& original) {
    auto mixed = original;
    replace(mixed, "    Video: 501", R"(    Texture: 402, "Texture::Missing normal", "" {
        Type: "TextureVideoClip"
        Version: 202
        FileName: "Textures/Absent.tga"
        RelativeFilename: "Textures/Absent.tga"
        Properties70: { P: "UVSet", "KString", "", "", "UVMap" }
    }
    Video: 501)");
    replace(mixed, "    C: \"OO\",501,401", "    C: \"OO\",501,401\n    C: \"OP\",402,301,\"NormalMap\"");
    write(directory / "Workshop.fbx", mixed);
    bool missing = false;
    try {
        static_cast<void>(assets::load_fbx(directory / "Workshop.fbx"));
    } catch (assets::MissingTextureDependency const&) {
        missing = true;
    }
    require(missing, "Strict FBX import must classify an absent image as a recoverable image failure.");
    std::set<Path> files;
    auto const     recovered = assets::load_fbx(directory / "Workshop.fbx", [&](auto const& path, auto) { files.insert(path); }, true,
                                                {.allow_missing_textures = true});
    require(std::ranges::any_of(recovered.material_sources,
                                [](auto const& member) { return member.missing_bindings == std::vector<std::string>{"normal_texture"}; }) &&
                std::ranges::find(recovered.missing_images, std::filesystem::path("Textures/Absent.tga")) != recovered.missing_images.end(),
            "FBX recovery must distinguish unavailable inputs from authored clears.");
    require(recovered.import_options.allow_missing_textures && recovered.meshes.size() == 2 && recovered.instances.size() == 4 &&
                recovered.images.size() == 1 && material(recovered, "Painted").base_color_texture.image &&
                !material(recovered, "Painted").normal_texture.image && material(recovered, "Painted").opacity == 0.75F &&
                files.size() == 2 && !files.contains(Path("Textures/Absent.tga")) &&
                std::ranges::any_of(recovered.diagnostics,
                                    [](auto const& d) { return d.find("Imported without this texture") != std::string::npos; }),
            "Explicit FBX recovery must retain geometry, material factors, valid images, and only the existing dependency closure.");
    auto directory_reference = original;
    replace_all(directory_reference, "Textures/Colors.tga", ".");
    write(directory / "Workshop.fbx", directory_reference);
    auto const directory_result = assets::load_fbx(directory / "Workshop.fbx", {}, true, {.allow_missing_textures = true});
    require(directory_result.images.empty() && directory_result.meshes.size() == 2 && !directory_result.diagnostics.empty(),
            "A directory-valued exporter image reference must permit explicit geometry/material recovery without guessed images.");
    write(directory / "Workshop.fbx", mixed);
    write(directory / "Textures/Absent.tga", "corrupt existing texture");
    bool corrupt = false;
    try {
        static_cast<void>(assets::load_fbx(directory / "Workshop.fbx", {}, true, {.allow_missing_textures = true}));
    } catch (assets::MissingTextureDependency const&) {
        throw std::runtime_error("An existing corrupt FBX image was misclassified as missing.");
    } catch (std::exception const&) {
        corrupt = true;
    }
    require(corrupt, "Missing-texture recovery must not suppress corrupt image failures.");
    std::filesystem::remove(directory / "Textures/Absent.tga");
    auto ambiguous = original;
    replace_all(ambiguous, "Textures/Colors.tga", "Unavailable/Colors.tga");
    write(directory / "Workshop.fbx", ambiguous);
    std::filesystem::copy_file(directory / "Textures/Colors.tga", directory / "Colors.tga");
    bool rejected_ambiguity = false;
    try {
        static_cast<void>(assets::load_fbx(directory / "Workshop.fbx", {}, true, {.allow_missing_textures = true}));
    } catch (std::invalid_argument const& error) {
        rejected_ambiguity = std::string_view(error.what()).find("multiple nearby files") != std::string_view::npos;
    }
    require(rejected_ambiguity, "Recovery must not choose between ambiguous nearby texture candidates.");
    std::filesystem::remove(directory / "Colors.tga");
}

void components_and_colors(Path const& directory, std::string original) {
    replace(original, "    ObjectType: \"Model\" { Count: 4 }",
            "    ObjectType: \"Model\" { Count: 6 }\n    ObjectType: \"NodeAttribute\" { Count: 2 }");
    replace(original, "Objects: {", R"(Objects: {
    NodeAttribute: 701, "NodeAttribute::Camera", "Camera" {
        Properties70: {
            P: "NearPlane", "double", "Number", "", 10
            P: "FarPlane", "double", "Number", "", 100000
            P: "FieldOfView", "double", "Number", "", 60
            P: "AspectWidth", "double", "Number", "", 1920
            P: "AspectHeight", "double", "Number", "", 1080
        }
    }
    NodeAttribute: 702, "NodeAttribute::Spot", "Light" {
        Properties70: {
            P: "LightType", "enum", "", "", 2
            P: "Color", "Color", "", "A", 1,0.5,0.25
            P: "Intensity", "double", "Number", "", 200
            P: "InnerAngle", "double", "Number", "", 20
            P: "OuterAngle", "double", "Number", "", 40
            P: "DecayType", "enum", "", "", 2
            P: "CastShadows", "bool", "", "", 0
        }
    }
    Model: 703, "Model::Imported Camera", "Camera" { Version: 232 }
    Model: 704, "Model::Imported Spot", "Light" { Version: 232 }
)");
    replace(original, "Connections: {", R"(Connections: {
    C: "OO",701,703
    C: "OO",702,704
    C: "OO",703,0
    C: "OO",704,0
)");
    replace(original, "        LayerElementNormal: 0 {", R"(        LayerElementColor: 0 {
            Version: 101
            Name: "Color"
            MappingInformationType: "ByPolygonVertex"
            ReferenceInformationType: "Direct"
            Colors: *24 { a: 1,0,0,0.5, 0,1,0,1, 0,0,1,1, 1,0,0,0.5, 0,0,1,1, 1,1,1,1 }
        }
        LayerElementNormal: 0 {)");
    replace(
        original, "            LayerElement: { Type: \"LayerElementNormal\" TypedIndex: 0 }",
        "            LayerElement: { Type: \"LayerElementNormal\" TypedIndex: 0 }\n            LayerElement: { Type: \"LayerElementColor\" TypedIndex: 0 }");
    replace(
        original, "            P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\", 100,0,0",
        "            P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\", 100,0,0\n            P: \"Visibility\", \"Visibility\", \"\", \"A\", 0");
    auto const source = load(directory, original);
    require(source.cameras.size() == 1 && source.lights.size() == 1 && source.meshes.size() == 2 && source.instances.empty(),
            "Hidden FBX geometry must remain editable while cameras and lights are retained.");
    require(source.cameras[0].near_distance_m == .1F && source.cameras[0].far_distance_m == 1000.F &&
                source.lights[0].kind == assets::ModelLightSource::Kind::Spot && source.lights[0].intensity == 2.F &&
                !source.lights[0].shadows,
            "FBX camera unit conversion, spotlight type, intensity, and shadow flag must survive import.");
    require(!source.nodes.at(node(source, "Assembly")).visible && source.nodes.at(node(source, "Pivoted Panel")).visible,
            "FBX visibility must retain local state instead of flattening a hidden parent into its children.");
    require(std::ranges::any_of(source.meshes[0]->vertices,
                                [](auto const& vertex) { return vertex.color.x == 1 && vertex.color.y == 0 && vertex.color.w == .5F; }),
            "FBX per-corner vertex color and opacity must survive vertex welding.");
    frames(source);
}

std::vector<XMFLOAT4X4> pose_worlds(assets::AnimationSetAsset const& animation, assets::AnimationClip const* clip, float time,
                                    std::vector<assets::AnimationNode>& nodes) {
    using namespace DirectX;
    nodes = animation.nodes;
    if (clip)
        for (auto const& track : clip->tracks) {
            if (track.target != assets::AnimationTarget::Node)
                continue;
            std::vector<float> value(track.components);
            assets::sample_animation_track(track, time, value);
            auto& node = nodes.at(track.index);
            if (track.property == "translation")
                node.translation = {value[0], value[1], value[2]};
            if (track.property == "rotation")
                node.rotation = {value[0], value[1], value[2], value[3]};
            if (track.property == "scale")
                node.scale = {value[0], value[1], value[2]};
            if (track.property == "weights")
                node.morph_weights = std::move(value);
        }
    std::vector<XMFLOAT4X4>                worlds(nodes.size());
    std::vector<bool>                      built(nodes.size());
    std::function<XMFLOAT4X4(std::size_t)> world = [&](std::size_t index) {
        if (built[index])
            return worlds[index];
        auto const& node = nodes[index];
        XMFLOAT4X4  local = node.local_transform;
        if (!node.matrix_authored) {
            XMStoreFloat4x4(&local, XMMatrixScalingFromVector(XMLoadFloat3(&node.scale)) *
                                        XMMatrixRotationQuaternion(XMLoadFloat4(&node.rotation)) *
                                        XMMatrixTranslationFromVector(XMLoadFloat3(&node.translation)));
        }
        worlds[index] = node.parent ? multiply(local, world(*node.parent)) : local;
        built[index] = true;
        return worlds[index];
    };
    for (std::size_t index = 0; index < nodes.size(); ++index)
        static_cast<void>(world(index));
    return worlds;
}

void rig_animation(Path const& directory, char const* filename = "Rig.fbx", bool many_influences = false) {
    using namespace DirectX;
    auto const path = directory / filename;
    auto const source = assets::load_fbx(path);
    require(source.animation && source.meshes.size() == 1 && source.animation->skins.size() == 1 && source.animation->clips.size() == 2,
            "FBX rigs need durable rest nodes, skin palettes, morph targets and every source take.");
    assets::validate_animation_set(*source.animation);
    auto const  mesh_node = *source.nodes[node(source, "RigMesh Geometry")].animation_node;
    auto const& mesh = *source.meshes[0];
    require(mesh.skin_vertices.size() == 3 && mesh.morph_targets.size() == 2 && mesh.vertices[0].position.y == 0 &&
                source.animation->nodes[mesh_node].morph_weights == std::vector<float>{.5F, 0} &&
                source.animation->skins[0].joints.size() == (many_influences ? 7 : 3),
            "FBX staging must retain raw rest vertices, progressive rest weights and an identity fallback for unweighted vertices.");
    for (auto const& clip : source.animation->clips)
        require(near_value(clip.duration_seconds, 1), "FBX nonzero take starts must trim to native clip time zero.");

    ufbx_load_opts options{};
    options.target_axes = ufbx_axes_right_handed_y_up;
    options.target_unit_meters = 1;
    options.handedness_conversion_axis = UFBX_MIRROR_AXIS_Z;
    options.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    options.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_PRESERVE;
    options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
    options.evaluate_skinning = true;
    options.generate_missing_normals = true;
    ufbx_error                                              error{};
    auto const                                              source_path = path.string();
    std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> reference(ufbx_load_file(source_path.c_str(), &options, &error),
                                                                      &ufbx_free_scene);
    require(reference != nullptr, "The original FBX rig fixture must load in the reference evaluator.");
    auto compare = [&](assets::AnimationClip const* clip, float time) {
        auto const*                                             reference_scene = reference.get();
        std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> evaluated(nullptr, &ufbx_free_scene);
        if (clip) {
            auto const* stack = ufbx_find_anim_stack(reference.get(), clip->name.c_str());
            require(stack != nullptr, "A native FBX clip lost its source take name.");
            ufbx_evaluate_opts evaluation{};
            evaluation.evaluate_skinning = true;
            evaluated.reset(ufbx_evaluate_scene(reference.get(), stack->anim, stack->time_begin + time, &evaluation, &error));
            require(evaluated != nullptr, "The reference FBX evaluator must produce a posed scene.");
            reference_scene = evaluated.get();
        }
        std::vector<assets::AnimationNode> nodes;
        auto const                         worlds = pose_worlds(*source.animation, clip, time, nodes);
        auto const&                        skin = source.animation->skins[*nodes[mesh_node].skin];
        auto const                         inverse_mesh = XMMatrixInverse(nullptr, XMLoadFloat4x4(&worlds[mesh_node]));
        std::vector<XMFLOAT4X4>            palette(skin.joints.size());
        for (std::size_t joint = 0; joint < palette.size(); ++joint) {
            XMStoreFloat4x4(&palette[joint], XMLoadFloat4x4(&skin.inverse_bind_matrices[joint]) *
                                                 XMLoadFloat4x4(&worlds[skin.joints[joint]]) * inverse_mesh);
        }
        auto const  deformed = assets::deform_mesh(mesh, nodes[mesh_node].morph_weights, palette);
        auto const* object = ufbx_find_node(reference_scene, "RigMesh");
        require(object && object->mesh && object->mesh->skinned_position.exists, "The reference needs evaluated skin/morph vertices.");
        auto const& reference_mesh = *object->mesh;
        for (std::size_t vertex = 0; vertex < mesh.vertices.size(); ++vertex) {
            auto const          position = mesh.vertices[vertex].position;
            std::uint32_t const point = position.x == 1 ? 1 : position.y == 1 ? 2 : 0;
            auto const          found = std::find(reference_mesh.vertex_indices.begin(), reference_mesh.vertex_indices.end(), point);
            require(found != reference_mesh.vertex_indices.end(), "The reference control point must exist.");
            auto expected = ufbx_get_vertex_vec3(&reference_mesh.skinned_position,
                                                 static_cast<std::size_t>(found - reference_mesh.vertex_indices.begin()));
            if (reference_mesh.skinned_is_local)
                expected = ufbx_transform_position(&object->geometry_to_world, expected);
            XMFLOAT3 actual;
            XMStoreFloat3(&actual,
                          XMVector3TransformCoord(XMLoadFloat3(&deformed.vertices[vertex].position), XMLoadFloat4x4(&worlds[mesh_node])));
            require(
                near_value(actual.x, static_cast<float>(expected.x), .0002F) &&
                    near_value(actual.y, static_cast<float>(expected.y), .0002F) &&
                    near_value(actual.z, static_cast<float>(-expected.z), .0002F),
                "Native FBX morph-before-skin, geometric transforms, in-between targets and arbitrary weights must match source evaluation.");
        }
    };
    compare(nullptr, 0);
    for (auto const& clip : source.animation->clips)
        for (float time : {0.F, .25F, .5F, .75F, .9999F, 1.F})
            compare(&clip, time);
}

void rig_edge_cases(Path const& directory) {
    auto source = test::read_text_fixture(directory / "Rig.fbx");
    replace(source, "KeyAttrFlags: *2 { a: 4,4 }", "KeyAttrFlags: *2 { a: 2,2 }");
    for (auto const& [from, to] :
         std::array<std::pair<std::string_view, std::string_view>, 2>{{{"92372316000", "-46186158000"}, {"138558474000", "0"}}}) {
        while (source.find(from) != std::string::npos)
            replace(source, from, to);
    }
    replace(source, "Weights: *1 { a: 0.75 }", "Weights: *1 { a: 0.15 }");
    std::string clusters, connections;
    for (unsigned id = 403; id < 407; ++id) {
        auto const number = std::to_string(id);
        clusters += "  Deformer: " + number + ", \"SubDeformer::Cluster" + number +
                    "\", \"Cluster\" {\n"
                    "    Version: 100\n    Indexes: *1 { a: 1 }\n    Weights: *1 { a: 0.15 }\n"
                    "    Transform: *16 { a: 1,0,0,0, 0,1,0,0, 0,0,1,0, 2,0,1,1 }\n"
                    "    TransformLink: *16 { a: 1,0,0,0, 0,1,0,0, 0,0,1,0, 2,0,0,1 }\n  }\n";
        connections += "  C: \"OO\"," + number + ",400\n  C: \"OO\",302," + number + "\n";
    }
    replace(source, "  Geometry: 501,", clusters + "  Geometry: 501,");
    replace(source, "Connections: {", "Connections: {\n" + connections);
    write(directory / "RigEdges.fbx", source);
    rig_animation(directory, "RigEdges.fbx", true);
    auto const loaded = assets::load_fbx(directory / "RigEdges.fbx");
    require(std::ranges::any_of(loaded.meshes[0]->skin_vertices, [](auto const& range) { return range.count == 6; }),
            "Native FBX skinning must retain more than four influences per vertex.");
}
} // namespace

TEST(AssetsFbxImport, Contracts) {
    tajs::test::TestDirectory temp;
    auto const                directory = std::filesystem::absolute(temp.path()).lexically_normal() / "fbx-import";
    auto const                fixtures = std::filesystem::absolute(tajs::test::fixtures() / "fbx").lexically_normal();
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory.parent_path());
    std::filesystem::copy(fixtures, directory, std::filesystem::copy_options::recursive);
    auto const original = test::read_text_fixture(directory / "Workshop.fbx");
    fixture(directory);
    geometry_and_identity(directory, original);
    images_and_pbr(directory, original);
    malformed(directory, original);
    missing_texture_recovery(directory, original);
    components_and_colors(directory, original);
    rig_animation(directory);
    rig_edge_cases(directory);
}
