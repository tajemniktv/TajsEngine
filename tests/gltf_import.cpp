#include "engine/assets/gltf.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using tajs::assets::GltfAsset;
using tajs::assets::TextureAddress;
using Bytes = std::vector<std::uint8_t>;

constexpr std::array<std::uint8_t, 67> png{137, 80, 78, 71, 13, 10, 26, 10, 0,   0,   0, 13, 73, 72, 68, 82, 0,  0,   0,   1,   0,  0, 0,
                                           1,   8,  6,  0,  0,  0,  31, 21, 196, 137, 0, 0,  0,  10, 73, 68, 65, 84,  120, 156, 99, 0, 1,
                                           0,   0,  5,  0,  1,  13, 10, 45, 180, 0,   0, 0,  0,  73, 69, 78, 68, 174, 66,  96,  130};

constexpr std::string_view fixture = R"({
    "asset": {"version": "2.0"},
    "scene": 1,
    "scenes": [{"nodes": [3]}, {"nodes": [0, 2]}],
    "nodes": [
        {"name": "Parent", "translation": [5, 1, 3], "scale": [2, 3, 4], "children": [1]},
        {"name": "Caf\u00e9", "mesh": 0, "translation": [1, 0, 2]},
        {"name": "Mirrored \ud83c\udf03", "mesh": 0, "matrix": [-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 2, 0, -3, 1]},
        {"name": "Inactive", "mesh": 1}
    ],
    "meshes": [
        {"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_1": 2}, "indices": 1, "material": 0}]},
        {"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_1": 2}, "indices": 1, "material": 0}]}
    ],
    "extensionsUsed": ["KHR_materials_emissive_strength"],
    "materials": [{
        "pbrMetallicRoughness": {
            "baseColorFactor": [0.2, 0.4, 0.6, 0.9],
            "baseColorTexture": {"index": 0, "texCoord": 1},
            "metallicRoughnessTexture": {"index": 0, "texCoord": 1},
            "metallicFactor": 0.8,
            "roughnessFactor": 0.3
        },
        "normalTexture": {"index": 0, "texCoord": 1, "scale": 0.75},
        "occlusionTexture": {"index": 0, "texCoord": 1, "strength": 0.5},
        "emissiveTexture": {"index": 0, "texCoord": 1},
        "emissiveFactor": [0.5, 0.25, 0.125],
        "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 4}},
        "alphaMode": "MASK",
        "alphaCutoff": 0.4,
        "doubleSided": true
    }],
    "samplers": [{"wrapS": 33071, "wrapT": 33648}],
    "textures": [{"sampler": 0, "source": 0}],
    "images": [IMAGE],
    "buffers": [BUFFER],
    "bufferViews": [
        {"buffer": 0, "byteOffset": 0, "byteLength": 48, "byteStride": 16},
        {"buffer": 0, "byteOffset": 48, "byteLength": 2},
        {"buffer": 0, "byteOffset": 52, "byteLength": 24},
        {"buffer": 0, "byteOffset": 76, "byteLength": 6},
        {"buffer": 0, "byteOffset": 84, "byteLength": 12}
        EMBEDDED_VIEW
    ],
    "accessors": [
        {"bufferView": 0, "componentType": 5126, "type": "VEC3", "count": 3, "min": [0,0,1], "max": [2,1,1],
         "sparse": {"count": 2, "indices": {"bufferView": 1, "componentType": 5121}, "values": {"bufferView": 2}}},
        {"bufferView": 3, "componentType": 5123, "type": "SCALAR", "count": 3},
        {"bufferView": 4, "componentType": 5123, "normalized": true, "type": "VEC2", "count": 3}
    ]
})";

void require(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

bool near(float value, float expected) { return std::abs(value - expected) <= 0.0001f; }

template <class T, std::size_t Size> void append(Bytes& target, const std::array<T, Size>& values) {
    const auto  bytes = std::as_bytes(std::span(values));
    const auto* begin = reinterpret_cast<const std::uint8_t*>(bytes.data());
    target.insert(target.end(), begin, begin + bytes.size());
}

Bytes geometry_bytes() {
    Bytes bytes;
    append(bytes, std::array{0.0f, 0.0f, 1.0f, 101.0f, 0.0f, 0.0f, 1.0f, 102.0f, 0.0f, 0.0f, 1.0f, 103.0f});
    append(bytes, std::array<std::uint8_t, 4>{1, 2, 0, 0});
    append(bytes, std::array{2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f});
    append(bytes, std::array<std::uint16_t, 4>{0, 1, 2, 0});
    append(bytes, std::array<std::uint16_t, 6>{0, 0, 65535, 0, 0, 65535});
    require(bytes.size() == 96, "test fixture layout changed");
    return bytes;
}

void write(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    require(output.good(), "could not write importer test fixture");
}

void write(const std::filesystem::path& path, std::string_view bytes) {
    write(path, std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
}

std::string base64(std::span<const std::uint8_t> bytes) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string                result;
    for (std::size_t offset = 0; offset < bytes.size(); offset += 3) {
        const auto     remaining = bytes.size() - offset;
        const unsigned bits = (static_cast<unsigned>(bytes[offset]) << 16) |
                              (remaining >= 2 ? static_cast<unsigned>(bytes[offset + 1]) << 8 : 0) |
                              (remaining >= 3 ? bytes[offset + 2] : 0);
        result += alphabet[bits >> 18];
        result += alphabet[(bits >> 12) & 63];
        result += remaining >= 2 ? alphabet[(bits >> 6) & 63] : '=';
        result += remaining >= 3 ? alphabet[bits & 63] : '=';
    }
    return result;
}

void replace(std::string& text, std::string_view search, std::string_view value) {
    const auto start = text.find(search);
    require(start != std::string::npos, "test fixture replacement token missing");
    text.replace(start, search.size(), value);
}

std::string make_json(std::string_view image, std::string_view buffer, std::string_view view = {}) {
    std::string source(fixture);
    replace(source, "IMAGE", image);
    replace(source, "BUFFER", buffer);
    replace(source, "EMBEDDED_VIEW", view);
    return source;
}

Bytes make_glb() {
    auto geometry = geometry_bytes();
    append(geometry, png);
    auto json = make_json(R"({"bufferView": 5, "mimeType": "image/png"})", R"({"byteLength": 163})",
                          R"(, {"buffer": 0, "byteOffset": 96, "byteLength": 67})");
    while (json.size() % 4) {
        json += ' ';
    }
    while (geometry.size() % 4) {
        geometry.push_back(0);
    }
    Bytes      glb;
    const auto size = static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + geometry.size());
    append(glb, std::array<std::uint32_t, 5>{0x46546c67, 2, size, static_cast<std::uint32_t>(json.size()), 0x4e4f534a});
    glb.insert(glb.end(), json.begin(), json.end());
    append(glb, std::array<std::uint32_t, 2>{static_cast<std::uint32_t>(geometry.size()), 0x004e4942});
    glb.insert(glb.end(), geometry.begin(), geometry.end());
    return glb;
}

void check_asset(const GltfAsset& asset) {
    require(asset.instances.size() == 2 && asset.meshes.size() == 2 && asset.meshes[0] && !asset.meshes[1] &&
                asset.instances[0].mesh == 0 && asset.instances[1].mesh == 0,
            "shared geometry or selected glTF scene is incorrect");
    const auto& first = asset.instances[0];
    const auto& second = asset.instances[1];
    require(first.name == "Caf\xc3\xa9" && near(first.transform._11, 2) && near(first.transform._22, 3) && near(first.transform._33, 4) &&
                near(first.transform._41, 7) && near(first.transform._42, 1) && near(first.transform._43, -11),
            "nested glTF transform or UTF-8 name is incorrect");
    require(second.name == "Mirrored \xf0\x9f\x8c\x83" && near(second.transform._11, -1) && near(second.transform._41, 2) &&
                near(second.transform._43, 3),
            "mirrored explicit node matrix is incorrect");

    const auto& mesh = *asset.meshes[0];
    require(mesh.vertices.size() == 3 && mesh.indices == std::vector<std::uint32_t>({0, 1, 2}) && near(mesh.vertices[1].position.y, 1) &&
                near(mesh.vertices[1].uv1.y, 1) && near(mesh.vertices[2].position.x, 2) && near(mesh.vertices[2].uv1.x, 1) &&
                near(mesh.min.z, -1) && near(mesh.max.z, -1) && near(mesh.max.x, 2) && near(mesh.vertices[0].normal.z, -1) &&
                near(mesh.vertices[0].tangent.x, 1) && near(mesh.vertices[0].tangent.w, -1),
            "sparse geometry, LH winding or generated tangent frame is incorrect");

    const auto& surface = *asset.material_sources[0].surface;
    require(near(surface.base_color.y, 0.4f) && near(surface.opacity, 0.9f) && near(surface.alpha_cutoff, 0.4f) &&
                near(surface.roughness, 0.3f) && near(surface.metallic, 0.8f) && near(surface.emission.x, 2) &&
                near(surface.normal_scale, 0.75f) && near(surface.occlusion_strength, 0.5f) && surface.double_sided,
            "material factors were not imported");
    const auto& binding = surface.base_color_texture;
    require(binding.image && binding.image->encoded == Bytes(png.begin(), png.end()) && binding.texcoord == 1 &&
                binding.address_u == TextureAddress::Clamp && binding.address_v == TextureAddress::Mirror &&
                binding.image == surface.metallic_roughness_texture.image && binding.image == surface.normal_texture.image &&
                binding.image == surface.occlusion_texture.image && binding.image == surface.emissive_texture.image,
            "image payload, index reuse, UV set or sampler addressing is incorrect");
}

void check_rejected(const std::filesystem::path& path, std::string_view error) {
    try {
        (void)tajs::assets::load_gltf(path);
    } catch (const std::runtime_error& failure) {
        require(std::string_view(failure.what()).contains(error), failure.what());
        return;
    }
    throw std::runtime_error("invalid glTF fixture unexpectedly loaded");
}

void check_material_extensions(const std::filesystem::path& directory, std::string extended) {
    replace(extended, R"("extensionsUsed": ["KHR_materials_emissive_strength"])",
            R"("extensionsUsed": ["KHR_materials_emissive_strength","KHR_materials_ior","KHR_materials_specular",
                "KHR_materials_clearcoat","KHR_materials_sheen","KHR_materials_transmission","KHR_materials_volume",
                "KHR_materials_diffuse_transmission","KHR_materials_dispersion"],
               "extensionsRequired": ["KHR_materials_ior","KHR_materials_specular","KHR_materials_clearcoat",
                "KHR_materials_sheen","KHR_materials_transmission","KHR_materials_volume",
                "KHR_materials_diffuse_transmission","KHR_materials_dispersion"])");
    replace(extended, R"("extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 4}})", R"(
        "extensions": {
            "KHR_materials_emissive_strength": {"emissiveStrength": 4},
            "KHR_materials_ior": {"ior": 1.8},
            "KHR_materials_specular": {"specularFactor": 0.5, "specularColorFactor": [1.5, 0.6, 0.7],
                "specularTexture": {"index": 0, "texCoord": 1}, "specularColorTexture": {"index": 0, "texCoord": 1}},
            "KHR_materials_clearcoat": {"clearcoatFactor": 0.9, "clearcoatRoughnessFactor": 0.2,
                "clearcoatTexture": {"index": 0, "texCoord": 1}, "clearcoatRoughnessTexture": {"index": 0, "texCoord": 1},
                "clearcoatNormalTexture": {"index": 0, "texCoord": 1, "scale": 0.75}},
            "KHR_materials_sheen": {"sheenColorFactor": [0.1, 0.2, 0.4], "sheenRoughnessFactor": 0.8,
                "sheenColorTexture": {"index": 0, "texCoord": 1}, "sheenRoughnessTexture": {"index": 0, "texCoord": 1}},
            "KHR_materials_transmission": {"transmissionFactor": 0.45, "transmissionTexture": {"index": 0, "texCoord": 1}},
            "KHR_materials_volume": {"thicknessFactor": 0.15, "thicknessTexture": {"index": 0, "texCoord": 1},
                "attenuationColor": [0.4, 0.7, 0.9], "attenuationDistance": 0.75},
            "KHR_materials_diffuse_transmission": {"diffuseTransmissionFactor": 0.1,
                "diffuseTransmissionColorFactor": [0.6, 0.8, 1.0], "diffuseTransmissionTexture": {"index": 0, "texCoord": 1},
                "diffuseTransmissionColorTexture": {"index": 0, "texCoord": 1}},
            "KHR_materials_dispersion": {"dispersion": 0.23}
        })");
    const auto optical_path = directory / "optical.gltf";
    write(optical_path, extended);
    const auto asset = tajs::assets::load_gltf(optical_path);
    check_asset(asset);
    const auto& m = *asset.material_sources[0].surface;
    require(near(m.index_of_refraction, 1.8f) && near(m.specular_factor, 0.5f) && near(m.specular_color.x, 1.5f) && near(m.coat, 0.9f) &&
                near(m.coat_roughness, 0.2f) && near(m.coat_normal_scale, 0.75f) && near(m.sheen_color.z, 0.4f) &&
                near(m.sheen_roughness, 0.8f) && near(m.transmission, 0.45f) && near(m.thickness_m, 0.15f) &&
                near(m.attenuation_color.y, 0.7f) && near(m.attenuation_distance_m, 0.75f) && near(m.diffuse_transmission, 0.1f) &&
                near(m.diffuse_transmission_color.x, 0.6f) && near(m.dispersion, 0.23f),
            "glTF optical extensions must retain their authored values");
    for (const auto* map : {&m.specular_texture, &m.specular_color_texture, &m.coat_texture, &m.coat_roughness_texture,
                            &m.coat_normal_texture, &m.sheen_color_texture, &m.sheen_roughness_texture, &m.transmission_texture,
                            &m.thickness_texture, &m.diffuse_transmission_texture, &m.diffuse_transmission_color_texture}) {
        require(*map == m.base_color_texture, "extension maps must preserve image sharing, UVs and sampler addressing");
    }

    auto omitted_distance = extended;
    replace(omitted_distance, R"(, "attenuationDistance": 0.75)", "");
    write(optical_path, omitted_distance);
    require(tajs::assets::load_gltf(optical_path).material_sources[0].surface->attenuation_distance_m == 0,
            "The glTF infinite attenuation default must map to native zero");

    auto invalid = extended;
    replace(invalid, R"("ior": 1.8)", R"("ior": 0.5)");
    write(optical_path, invalid);
    check_rejected(optical_path, "extension has an out-of-range factor");

    replace(extended, R"("ior": 1.8)", R"("ior": 0)");
    write(optical_path, extended);
    require(tajs::assets::load_gltf(optical_path).material_sources[0].surface->index_of_refraction == 0,
            "The Khronos IOR-zero compatibility sentinel must survive import");
}

void check_missing_texture_recovery(std::filesystem::path const& directory) {
    auto const path = directory / "recover.gltf";
    auto       source =
        make_json(R"({"uri": "caf%C3%A9%20image.png"}, {"uri": "absent.png"})", R"({"uri": "caf%C3%A9%20buffer.bin", "byteLength": 96})");
    replace(source, R"("textures": [{"sampler": 0, "source": 0}])", R"("textures": [{"sampler": 0, "source": 0}, {"source": 1}])");
    replace(source, R"("baseColorTexture": {"index": 0)", R"("baseColorTexture": {"index": 1)");
    std::filesystem::remove_all(directory / "absent.png");
    write(path, source);
    bool missing = false;
    try {
        static_cast<void>(tajs::assets::load_gltf(path));
    } catch (tajs::assets::MissingTextureDependency const&) {
        missing = true;
    }
    require(missing, "Strict glTF import must classify only the missing image as recoverable.");
    std::set<std::filesystem::path> files;
    auto const                      recovered =
        tajs::assets::load_gltf(path, [&](auto const& name, auto) { files.insert(name); }, true, {.allow_missing_textures = true});
    auto const& material = *recovered.material_sources[0].surface;
    require(recovered.import_options.allow_missing_textures && recovered.instances.size() == 2 && recovered.images.size() == 1 &&
                !material.base_color_texture.image && material.normal_texture.image && near(material.base_color.x, 0.2F) &&
                near(material.roughness, 0.3F) && files.size() == 3 && !files.contains(std::filesystem::path("absent.png")) &&
                !recovered.diagnostics.empty(),
            "Explicit glTF recovery must retain geometry, material factors, valid image maps, and only existing dependency bytes.");
    write(directory / "absent.png", "corrupt existing image");
    bool corrupt = false;
    try {
        static_cast<void>(tajs::assets::load_gltf(path, {}, true, {.allow_missing_textures = true}));
    } catch (tajs::assets::MissingTextureDependency const&) {
        throw std::runtime_error("An existing invalid glTF image was misclassified as missing.");
    } catch (std::exception const&) {
        corrupt = true;
    }
    require(corrupt, "glTF missing-image recovery must not suppress invalid image data.");
    replace(source, "caf%C3%A9%20buffer.bin", "absent-buffer.bin");
    write(path, source);
    bool buffer = false;
    try {
        static_cast<void>(tajs::assets::load_gltf(path, {}, true, {.allow_missing_textures = true}));
    } catch (tajs::assets::MissingTextureDependency const&) {
        throw std::runtime_error("A missing glTF geometry buffer was misclassified as an image.");
    } catch (std::exception const&) {
        buffer = true;
    }
    require(buffer, "glTF texture recovery must never omit required geometry buffers.");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        require(argc == 2, "expected importer test output directory");
        const std::filesystem::path directory(argv[1]);
        std::filesystem::create_directories(directory);
        const auto geometry = geometry_bytes();
        write(directory / L"caf\u00e9 buffer.bin", geometry);
        write(directory / L"caf\u00e9 image.png", png);

        const auto external = make_json(R"({"uri": "caf%C3%A9%20image.png"})", R"({"uri": "caf%C3%A9%20buffer.bin", "byteLength": 96})");
        write(directory / L"external.gltf", external);
        check_asset(tajs::assets::load_gltf(directory / L"external.gltf"));

        const auto inline_json = make_json("{\"uri\":\"data:image/png;base64," + base64(png) + "\"}",
                                           "{\"byteLength\":96,\"uri\":\"data:application/octet-stream;base64," + base64(geometry) + "\"}");
        write(directory / L"inline.gltf", inline_json);
        check_asset(tajs::assets::load_gltf(directory / L"inline.gltf"));

        write(directory / L"embedded.glb", make_glb());
        check_asset(tajs::assets::load_gltf(directory / L"embedded.glb"));

        check_material_extensions(directory, external);
        check_missing_texture_recovery(directory);

        auto blended = external;
        replace(blended, R"("alphaMode": "MASK")", R"("alphaMode": "BLEND")");
        write(directory / "blended.gltf", blended);
        auto const  blended_asset = tajs::assets::load_gltf(directory / "blended.gltf");
        auto const& blended_surface = *blended_asset.material_sources[0].surface;
        require(blended_surface.alpha_blend && near(blended_surface.opacity, 0.9F) && blended_surface.alpha_cutoff == 0 &&
                    blended_surface.transmission == 0 && blended_surface.base_color_texture.image,
                "glTF BLEND must preserve opacity and the color map independently from physical transmission");

        auto opaque = external;
        replace(opaque, R"("alphaMode": "MASK")", R"("alphaMode": "OPAQUE")");
        write(directory / "opaque.gltf", opaque);
        auto const opaque_asset = tajs::assets::load_gltf(directory / "opaque.gltf");
        require(!opaque_asset.material_sources[0].surface->alpha_blend && opaque_asset.material_sources[0].surface->alpha_cutoff == 0,
                "glTF OPAQUE must keep blending and masking disabled despite stored alpha factors");

        auto unlit = external;
        replace(unlit, R"("extensionsUsed": ["KHR_materials_emissive_strength"])",
                R"("extensionsUsed": ["KHR_materials_unlit","KHR_xmp"],
                   "extensionsRequired": ["KHR_materials_unlit","KHR_xmp"])");
        replace(unlit, R"("extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 4}})",
                R"("extensions": {"KHR_materials_unlit": {}})");
        write(directory / "unlit.gltf", unlit);
        require(tajs::assets::load_gltf(directory / "unlit.gltf").material_sources[0].surface->unlit,
                "Required unlit must survive import alongside metadata");

        auto malformed = external;
        replace(malformed, "\"byteOffset\": 52", "\"byteOffset\": 18446744073709551600");
        write(directory / L"malformed.gltf", malformed);
        check_rejected(directory / L"malformed.gltf", "buffer view");

        auto unsupported = external;
        replace(unsupported, "\"scene\": 1", "\"extensionsRequired\": [\"KHR_draco_mesh_compression\"], \"scene\": 1");
        write(directory / L"unsupported.gltf", unsupported);
        check_rejected(directory / L"unsupported.gltf", "Required glTF extension is unsupported");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
