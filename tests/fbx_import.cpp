#include "engine/assets/fbx.h"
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
using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4X4;

void require(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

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
    require(std::ranges::any_of(source.diagnostics, [](auto const& d) { return d.find("animation is not imported") != std::string::npos; }),
            "An animated source must explicitly report that this import captures only the default static pose.");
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
}

void malformed(Path const& directory, std::string const& original) {
    rejected(directory, "not an FBX file", "Could not parse FBX");
    auto broken = original;
    replace(broken, "a: 0,1,-3,0,2,-4", "a: 0,99,-3,0,2,-4");
    rejected(directory, broken, "Could not parse FBX");
    broken = original;
    replace(broken, "\"\", \"UVMap\"", "\"\", \"MissingUV\"");
    rejected(directory, broken, "UV set missing");
    broken = original;
    replace_all(broken, "Textures/Colors.tga", "Textures/Absent.tga");
    rejected(directory, broken, "dependency is missing");
    broken = original;
    replace(broken, "0,0,0,100,0,0,100,100,0,0,100,0", "0,0,0,0,0,0,100,100,0,0,100,0");
    rejected(directory, broken, "collapses");
    broken = original;
    replace(broken, "            P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\", 100,0,0",
            "            P: \"Lcl Scaling\", \"Lcl Scaling\", \"\", \"A\", 0,1,1");
    rejected(directory, broken, "singular");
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
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "Expected FBX test output and fixture directories.");
        auto const directory = std::filesystem::absolute(argv[1]).lexically_normal() / "fbx-import";
        auto const fixtures = std::filesystem::absolute(argv[2]).lexically_normal();
        std::filesystem::remove_all(directory);
        std::filesystem::create_directories(directory.parent_path());
        std::filesystem::copy(fixtures, directory, std::filesystem::copy_options::recursive);
        auto const original = read(directory / "Workshop.fbx");
        fixture(directory);
        geometry_and_identity(directory, original);
        images_and_pbr(directory, original);
        malformed(directory, original);
        missing_texture_recovery(directory, original);
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
