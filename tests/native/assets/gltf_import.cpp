#include "tests/support/environment.h"
#include "engine/assets/gltf.h"
#include "engine/assets/native_import.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/image.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/authoring.h"
#include "engine/assets/import_material.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/assets/blend_stream.h"
#include "engine/assets/native_asset_codec.h"
#include "tests/fixtures/gltf_codec_fixtures.h"

#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <format>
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

using tajs::test::require;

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

Bytes make_glb(std::span<std::uint8_t const> image = png) {
    auto       geometry = geometry_bytes();
    auto const offset = geometry.size();
    geometry.insert(geometry.end(), image.begin(), image.end());
    auto json = make_json(R"({"bufferView": 5, "mimeType": "image/png"})", std::format(R"({{"byteLength": {}}})", geometry.size()),
                          std::format(R"(, {{"buffer": 0, "byteOffset": {}, "byteLength": {}}})", offset, image.size()));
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
                near(surface.roughness, 0.3f) && near(surface.metallic, 0.8f) && near(surface.emission.x * surface.emission_strength, 2) &&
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

void check_texture_filters(std::filesystem::path const& directory, std::string_view source) {
    using namespace tajs::assets;
    struct Minification {
        int              value;
        TextureFilter    filter;
        TextureMipFilter mipmaps;
    };
    constexpr std::array choices{Minification{9728, TextureFilter::Nearest, TextureMipFilter::None},
                                 Minification{9729, TextureFilter::Linear, TextureMipFilter::None},
                                 Minification{9984, TextureFilter::Nearest, TextureMipFilter::Nearest},
                                 Minification{9985, TextureFilter::Linear, TextureMipFilter::Nearest},
                                 Minification{9986, TextureFilter::Nearest, TextureMipFilter::Linear},
                                 Minification{9987, TextureFilter::Linear, TextureMipFilter::Linear}};
    auto                 document = nlohmann::json::parse(source);
    auto const           path = directory / "texture-filters.gltf";
    for (int mag : {9728, 9729}) {
        for (auto const min : choices) {
            document["samplers"][0]["magFilter"] = mag;
            document["samplers"][0]["minFilter"] = min.value;
            write(path, document.dump());
            auto const            imported = load_gltf(path);
            auto const&           binding = imported.material_sources[0].surface->base_color_texture;
            TextureSampling const expected{min.filter, mag == 9728 ? TextureFilter::Nearest : TextureFilter::Linear, min.mipmaps};
            require(binding.sampling == expected && binding.address_u == TextureAddress::Clamp &&
                        binding.address_v == TextureAddress::Mirror,
                    "Every glTF min/mag enum must preserve its exact filter and address behavior.");
            MaterialAsset native;
            native.surface = *imported.material_sources[0].surface;
            native.textures[0] = {.texture = {3U, 7U},
                                  .texcoord = binding.texcoord,
                                  .address_u = binding.address_u,
                                  .address_v = binding.address_v,
                                  .transform = binding.transform,
                                  .sampling = binding.sampling};
            AssetRecord record{.id = {5U, 9U}, .name = "Sampler test", .payload = std::make_shared<AssetPayload const>(native)};
            auto const  encoded = encode_native_asset(record, directory);
            auto const  decoded = decode_native_asset(encoded, directory);
            require(decoded.get<MaterialAsset>()->textures[0] == native.textures[0],
                    "Native materials must retain minification, magnification and mip filtering on reopen.");
            auto old_format = nlohmann::json::parse(encoded);
            old_format["payload"]["parameters"]["base_color_texture"].erase("sampling");
            require(decode_native_asset(old_format.dump(), directory).get<MaterialAsset>()->textures[0].sampling == TextureSampling{},
                    "Older native texture bindings must retain the original linear/trilinear default.");
        }
    }
    document["samplers"][0].erase("minFilter");
    document["samplers"][0].erase("magFilter");
    write(path, document.dump());
    require(load_gltf(path).material_sources[0].surface->base_color_texture.sampling == TextureSampling{},
            "Omitted glTF filter parameters must keep the renderer's established default.");
    document["samplers"][0]["magFilter"] = 9987;
    write(path, document.dump());
    check_rejected(path, "filter");
    document["samplers"][0]["magFilter"] = 9729;
    document["samplers"][0]["minFilter"] = 9999;
    write(path, document.dump());
    check_rejected(path, "filter");
}

void check_scattering_extensions(std::filesystem::path const& directory, std::string_view source) {
    auto document = nlohmann::json::parse(source);
    document["extensionsUsed"] = {"KHR_materials_scatter", "KHR_materials_retroreflection", "KHR_materials_transmission",
                                  "KHR_texture_transform"};
    document["extensionsRequired"] = document["extensionsUsed"];
    document["materials"][0]["extensions"] = {
        {"KHR_materials_transmission", {{"transmissionFactor", .7F}}},
        {"KHR_materials_scatter",
         {{"scatterStrengthFactor", .6F},
          {"multiscatterColorFactor", {.2F, .4F, .8F}},
          {"scatterAnisotropy", -.9F},
          {"scatterStrengthTexture", {{"index", 0}, {"texCoord", 1}}},
          {"multiscatterColorTexture", {{"index", 0}, {"texCoord", 1}}}}},
        {"KHR_materials_retroreflection",
         {{"retroreflectionFactor", .4F},
          {"retroreflectionTexture",
           {{"index", 0},
            {"texCoord", 0},
            {"extensions",
             {{"KHR_texture_transform", {{"offset", {.2F, -.3F}}, {"scale", {2.F, .5F}}, {"rotation", .7F}, {"texCoord", 1}}}}}}}}}};
    auto const path = directory / "scattering-material.gltf";
    write(path, document.dump());
    auto const  imported = tajs::assets::load_gltf(path);
    auto const& material = *imported.material_sources[0].surface;
    require(near(material.scatter, .6F) && near(material.multiscatter_color.z, .8F) && near(material.scatter_anisotropy, -.9F) &&
                near(material.retroreflection, .4F) && material.scatter_texture.image == material.base_color_texture.image &&
                material.multiscatter_color_texture.texcoord == 1U && material.retroreflection_texture.texcoord == 1U &&
                near(material.retroreflection_texture.transform.offset[1], -.3F) &&
                near(material.retroreflection_texture.transform.rotation, .7F) &&
                material.retroreflection_texture.address_v == TextureAddress::Mirror,
            "Scattering and retroreflection must preserve factors, source images, samplers and per-texture UV transforms.");
    auto bad = document;
    bad["materials"][0]["extensions"]["KHR_materials_scatter"]["scatterAnisotropy"] = 1;
    write(path, bad.dump());
    check_rejected(path, "out-of-range");
    bad = document;
    bad["materials"][0]["extensions"]["KHR_materials_scatter"]["multiscatterColorFactor"] = {.1F, .2F, .3F, .4F};
    write(path, bad.dump());
    check_rejected(path, "three channels");
    bad = document;
    bad["materials"][0]["extensions"]["KHR_materials_retroreflection"]["retroreflectionTexture"]["index"] = 42;
    write(path, bad.dump());
    check_rejected(path, "out of range");
    bad = document;
    bad["materials"][0]["extensions"]["KHR_materials_diffuse_transmission"] = {{"diffuseTransmissionFactor", 0.F}};
    write(path, bad.dump());
    check_rejected(path, "compatible");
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

void check_extended_geometry(std::filesystem::path const& directory) {
    Bytes bytes;
    append(bytes, std::array<std::int16_t, 16>{0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 2, 2, 0, 0});
    append(bytes, std::array<std::uint8_t, 16>{255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 0, 255, 255, 255, 255});
    append(bytes, std::array<std::uint8_t, 4>{0, 1, 2, 3});
    append(bytes, std::array{1.0F, 2.0F, 3.0F, -1.0F, 0.0F, -2.0F});
    append(bytes, std::array{0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 1.0F, 1.0F});
    require(bytes.size() == 108U, "Extended glTF fixture layout changed.");
    auto document = nlohmann::json::parse(R"({
        "asset":{"version":"2.0"}, "scene":0, "scenes":[{"nodes":[0]}],
        "extensionsUsed":["KHR_mesh_quantization","KHR_texture_transform","EXT_mesh_gpu_instancing","KHR_lights_punctual","KHR_node_visibility"],
        "extensionsRequired":["KHR_mesh_quantization","KHR_texture_transform","EXT_mesh_gpu_instancing","KHR_lights_punctual","KHR_node_visibility"],
        "extensions":{"KHR_lights_punctual":{"lights":[{"type":"spot","color":[0.25,0.5,1],"intensity":20,
            "spot":{"innerConeAngle":0.2,"outerConeAngle":0.5}}]}},
        "nodes":[{"name":"Instances","mesh":0,"camera":0,"translation":[5,0,0],"children":[1],
            "extensions":{"EXT_mesh_gpu_instancing":{"attributes":{"TRANSLATION":3}},
                "KHR_lights_punctual":{"light":0},"KHR_node_visibility":{"visible":false}}},
            {"name":"Orthographic","camera":1}],
        "cameras":[{"type":"perspective","perspective":{"yfov":1,"znear":0.1,"aspectRatio":1.5}},
            {"type":"orthographic","orthographic":{"xmag":2,"ymag":3,"znear":0,"zfar":50}}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"COLOR_0":1,"TEXCOORD_1":4},"indices":2,"mode":5,"material":0}]}],
        "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"texCoord":0,
            "extensions":{"KHR_texture_transform":{"texCoord":1,"offset":[0.2,0.3],"scale":[2,-3],"rotation":1.5707963268}}}}}],
        "textures":[{"source":0}], "images":[{"uri":"caf%C3%A9%20image.png"}],
        "buffers":[{"byteLength":108}],
        "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":32,"byteStride":8},
            {"buffer":0,"byteOffset":32,"byteLength":16}, {"buffer":0,"byteOffset":48,"byteLength":4},
            {"buffer":0,"byteOffset":52,"byteLength":24}, {"buffer":0,"byteOffset":76,"byteLength":32}],
        "accessors":[{"bufferView":0,"componentType":5122,"count":4,"type":"VEC3","min":[0,0,0],"max":[2,2,0]},
            {"bufferView":1,"componentType":5121,"normalized":true,"count":4,"type":"VEC4"},
            {"bufferView":2,"componentType":5121,"count":4,"type":"SCALAR"},
            {"bufferView":3,"componentType":5126,"count":2,"type":"VEC3"},
            {"bufferView":4,"componentType":5126,"count":4,"type":"VEC2"}]
    })");
    document["buffers"][0]["uri"] = "data:application/octet-stream;base64," + base64(bytes);
    auto const path = directory / "extended-geometry.gltf";
    write(path, document.dump());
    auto const asset = tajs::assets::load_gltf(path);
    require(asset.instances.size() == 2U && asset.meshes.size() == 1U && asset.nodes.size() == 4U && !asset.nodes[0].mesh &&
                asset.nodes[1].mesh == 0U && asset.nodes[2].mesh == 0U && asset.nodes[1].parent == 0U && asset.nodes[2].parent == 0U &&
                !asset.nodes[0].visible,
            "GPU instances must become reusable mesh children without dropping their parent visibility.");
    require(near(asset.instances[0].transform._41, 6) && near(asset.instances[0].transform._42, 2) &&
                near(asset.instances[0].transform._43, -3) && near(asset.instances[1].transform._41, 4) &&
                near(asset.instances[1].transform._43, 2),
            "Instance transforms must compose in engine coordinates.");
    auto const& mesh = *asset.meshes[0];
    require(mesh.indices.size() == 6U && mesh.vertices.size() == 6U && near(mesh.max.x, 2) && near(mesh.max.y, 2),
            "Quantized strip geometry must triangulate without losing scale or bounds.");
    for (auto const& vertex : mesh.vertices) {
        require(near(vertex.normal.z, -1), "Triangle strips must retain alternating winding before handedness conversion.");
        if (vertex.position.x == 0 && vertex.position.y == 2) {
            require(vertex.color.z == 1 && vertex.color.w == 0, "Flat-normal generation must retain vertex color and alpha.");
        } else if (vertex.position.x == 2 && vertex.position.y == 0) {
            require(vertex.color.y == 1 && near(vertex.color.w, 128.0F / 255.0F), "Normalized vertex color conversion is incorrect.");
        }
    }
    auto const& binding = asset.material_sources[0].surface->base_color_texture;
    require(binding.texcoord == 1U && near(binding.transform.offset[0], .2F) && near(binding.transform.offset[1], .3F) &&
                binding.transform.scale[0] == 2 && binding.transform.scale[1] == -3 && near(binding.transform.rotation, DirectX::XM_PIDIV2),
            "Texture transforms must preserve signed scales, radians and their UV override.");
    require(asset.cameras.size() == 2U && asset.nodes[0].camera == 0U && asset.nodes[3].camera == 1U && !asset.cameras[0].far_distance_m &&
                asset.cameras[0].aspect_ratio == 1.5F &&
                asset.cameras[1].projection == tajs::assets::ModelCameraSource::Projection::Orthographic &&
                asset.cameras[1].orthographic_magnification.x == 2 && asset.cameras[1].orthographic_magnification.y == 3 &&
                asset.cameras[1].near_distance_m == 0 && asset.cameras[1].far_distance_m == 50,
            "Camera staging must preserve finite/infinite projection and orthographic magnification.");
    require(asset.lights.size() == 1U && asset.nodes[0].light == 0U && !asset.lights[0].range_m &&
                asset.lights[0].kind == tajs::assets::ModelLightSource::Kind::Spot && asset.lights[0].intensity == 20 &&
                near(asset.lights[0].inner_cone_radians, .2F) && near(asset.lights[0].outer_cone_radians, .5F),
            "Punctual lights must preserve SI intensity, cone angles and unbounded range.");
    document["meshes"][0]["primitives"][0]["mode"] = 6;
    write(path, document.dump());
    require(tajs::assets::load_gltf(path).meshes[0]->indices.size() == 6U, "Triangle fans must expand into triangle lists.");
    std::array<std::vector<std::uint32_t>, 4> const expected_indices{
        std::vector<std::uint32_t>{0, 1, 2, 3}, std::vector<std::uint32_t>{0, 1, 2, 3}, std::vector<std::uint32_t>{0, 1, 1, 2, 2, 3, 3, 0},
        std::vector<std::uint32_t>{0, 1, 1, 2, 2, 3}};
    for (unsigned mode = 0; mode < 4; ++mode) {
        document["meshes"][0]["primitives"][0]["mode"] = mode;
        write(path, document.dump());
        auto const  staged = tajs::assets::load_gltf(path);
        auto const& points_or_lines = *staged.meshes.at(0);
        require(points_or_lines.topology == (mode == 0 ? tajs::assets::MeshTopology::Points : tajs::assets::MeshTopology::Lines) &&
                    points_or_lines.indices == expected_indices[mode] && points_or_lines.vertices.size() == 4 &&
                    points_or_lines.shading == tajs::assets::MeshShading::Unlit,
                "glTF point/line topology, source vertex order and missing-normal material policy must survive native staging.");
    }
    document["nodes"][0]["extensions"]["KHR_node_visibility"]["visible"] = "false";
    write(path, document.dump());
    check_rejected(path, "must be a boolean");
}

void check_compressed_geometry(std::filesystem::path const& directory) {
    auto  document = nlohmann::json::parse(R"({"asset":{"version":"2.0"},
        "extensionsUsed":["KHR_draco_mesh_compression"],"extensionsRequired":["KHR_draco_mesh_compression"],
        "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
        "buffers":[{"byteLength":124}],"bufferViews":[{"buffer":0,"byteLength":99},
            {"buffer":0,"byteOffset":100,"byteLength":24}],
        "accessors":[{"componentType":5126,"count":3,"type":"VEC3","min":[0,0,1],"max":[2,1,1]},
            {"componentType":5121,"count":3,"type":"VEC4","normalized":true},
            {"componentType":5123,"count":3,"type":"SCALAR"},
            {"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"COLOR_0":1,"TEXCOORD_0":3},"indices":2,
            "extensions":{"KHR_draco_mesh_compression":{"bufferView":0,"attributes":{"POSITION":42,"COLOR_0":99}}}}]}]})");
    Bytes bytes(tajs::test::draco_triangle_id42.begin(), tajs::test::draco_triangle_id42.end());
    bytes.resize(100U);
    append(bytes, std::array{0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F});
    document["buffers"][0]["uri"] = "data:application/octet-stream;base64," + base64(bytes);
    auto const path = directory / "compressed-geometry.gltf";
    write(path, document.dump());
    auto const asset = tajs::assets::load_gltf(path);
    require(asset.meshes.size() == 1U && asset.meshes[0]->vertices.size() == 3U && asset.meshes[0]->indices.size() == 3U,
            "Draco geometry must produce a complete native triangle mesh.");
    for (auto const& vertex : asset.meshes[0]->vertices) {
        require(vertex.position.z == -1 && near(vertex.normal.z, -1), "Decoded Draco geometry must use native winding and coordinates.");
        if (vertex.position.x == 2) {
            require(vertex.uv.x == 1 && vertex.uv.y == 0 && vertex.color.y == 1 && near(vertex.color.w, 128.0F / 255.0F),
                    "The Draco importer lost normalized color or its separate uncompressed UV accessor.");
        }
    }
    document["accessors"][0]["count"] = 4;
    write(path, document.dump());
    check_rejected(path, "glTF document is invalid");
}
} // namespace

TEST(AssetsGltfImport, ReviewCompressionPerOwnedTexture) {
    using namespace tajs::assets;
    tajs::test::TestDirectory temp;
    auto const                source = temp.path() / "two.gltf";
    std::filesystem::create_directories(temp.path());
    auto doc = nlohmann::json::parse(make_json(R"({"uri":"color.png"},{"uri":"normal.png"})", R"({"uri":"geometry.bin","byteLength":96})"));
    doc["textures"].push_back({{"source", 1}});
    auto& material = doc["materials"][0];
    material["normalTexture"]["index"] = 1;
    material.erase("occlusionTexture");
    material.erase("emissiveTexture");
    material["pbrMetallicRoughness"].erase("metallicRoughnessTexture");
    write(source, doc.dump());
    write(temp.path() / "geometry.bin", geometry_bytes());
    write(temp.path() / "color.png", tajs::platform::encode_texture_png({16, 16, Bytes(1024, 64)}));
    write(temp.path() / "normal.png", tajs::platform::encode_texture_png({16, 16, Bytes(1024, 192)}));
    NativeImportProposal proposal{};
    proposal.source = read_native_import(source, AssetKind::Scene);
    AssetDatabase draft;
    prepare_native_import(draft, proposal);
    std::string color, normal;
    for (auto const& row : proposal.review.rows) {
        ASSERT_FALSE(row.blocking) << row.detail;
        if (!row.key.starts_with("compression:"))
            continue;
        EXPECT_EQ(row.selected, "automatic");
        ASSERT_FALSE(row.choices.empty());
        if (row.title.ends_with("color")) {
            color = row.key;
            EXPECT_EQ(row.choices.front().label, "Auto (BC3)");
            EXPECT_FALSE(row.allows("bc1"));
            EXPECT_FALSE(row.allows("bc5"));
            EXPECT_FALSE(row.allows("normal_error"));
        } else if (row.title.ends_with("normal")) {
            normal = row.key;
            EXPECT_EQ(row.choices.front().label, "Auto (BC5 XY)");
            EXPECT_TRUE(row.allows("bc5"));
            EXPECT_TRUE(row.allows("normal_error"));
        }
    }
    ASSERT_FALSE(color.empty());
    ASSERT_FALSE(normal.empty());
    auto check = [&](std::string const& color_choice, std::string const& normal_choice, TextureCompression c, TextureCompression n) {
        AssetDatabase isolated;
        proposal.decisions = {{color, color_choice}, {normal, normal_choice}};
        prepare_native_import(isolated, proposal);
        for (auto const& row : proposal.review.rows)
            ASSERT_FALSE(row.blocking) << row.detail;
        accept_native_import(isolated, proposal);
        unsigned count = 0;
        for (auto const& record : isolated.records()) {
            if (!record.get<MaterialAsset>())
                continue;
            auto const resolved = isolated.resolve_material(record.id);
            EXPECT_EQ(resolved.base_color_texture.compression, c);
            EXPECT_EQ(resolved.normal_texture.compression, n);
            ++count;
        }
        EXPECT_EQ(count, 1U);
    };
    using enum TextureCompression;
    check("bc7", "bc7", BC7, BC7);
    check("none", "automatic", None, BC5);
    check("automatic", "automatic", BC3, BC5);
    // Equal RGB codes encode the diagonal direction exactly in mode 6.
    // Reconstructing Z from XY moves it by more than five degrees.
    check("automatic", "normal_error", BC3, BC7);
    AssetDatabase invalid;
    proposal.decisions = {{color, "bc5"}};
    prepare_native_import(invalid, proposal);
    EXPECT_TRUE(proposal.review.blocked());
    EXPECT_THROW(accept_native_import(invalid, proposal), std::exception);
}

TEST(AssetsGltfImport, OfflineTextureCompressionEditRebuildsEmbeddedImage) {
    using namespace tajs::assets;
    using namespace tajs::scene;
    tajs::test::TestDirectory temp;
    auto const                source = temp.path() / "embedded.glb";
    auto const                path = temp.path() / "Project/Offline.tproject";
    auto const                encoded = tajs::platform::encode_texture_png({4, 4, Bytes(64, 127)});
    write(source, make_glb(encoded));
    create_native_project(path, "Offline");
    AssetId id{};
    {
        NativeProject project(path);
        auto          revisions = project_asset_revisions(project);
        auto const    before = project.asset_store().load_catalog();
        auto          draft = before;
        apply_native_import(draft, read_native_import(source, AssetKind::Scene), {.project_root = path.parent_path()});
        for (auto const& record : draft.records())
            if (record.get<Texture2DAsset>() && !before.find(record.id)) {
                id = record.id;
                break;
            }
        ASSERT_TRUE(id);
        write_project_changes(project, before, draft, revisions);
    }
    ASSERT_TRUE(std::filesystem::remove(source));
    {
        NativeProject project(path);
        auto          revisions = project_asset_revisions(project);
        auto const    before = project.asset_store().load_catalog();
        auto          draft = before;
        ASSERT_TRUE(apply_asset_edit(draft, {.operation = AssetOperation::SetTextureCompression, .asset = id, .value = "bc7"}).changed);
        write_project_changes(project, before, draft, revisions);
    }
    NativeProject reopened(path);
    auto          draft = reopened.asset_store().load_catalog();
    auto const&   texture = *draft.find(id)->get<Texture2DAsset>();
    EXPECT_TRUE(texture.compression_override);
    EXPECT_EQ(texture.compression, TextureCompression::BC7);
    ASSERT_TRUE(std::ranges::equal(texture.image->bytes(), encoded));
    auto const product =
        cached_texture_product(texture.image->bytes(), {.compression = texture.compression, .generate_mips = false}, {.enabled = false});
    EXPECT_EQ(product.bytes.size(), 16U);
    ASSERT_TRUE(apply_asset_edit(draft, {.operation = AssetOperation::SetTextureCompression, .asset = id, .value = "automatic"}).changed);
    EXPECT_FALSE(draft.find(id)->get<Texture2DAsset>()->compression_override);
}

TEST(AssetsL2Geometry, SparseGltfInstanceHits) {
    tajs::test::TestDirectory temp;
    auto                      path = temp.path() / "instances.glb";
    write(path, make_glb());
    auto asset = tajs::assets::load_gltf(path);
    ASSERT_EQ(asset.instances.size(), 2U);
    ASSERT_TRUE(asset.meshes.at(0));
    auto const& mesh = *asset.meshes.at(0);
    using namespace tajs::renderer;
    auto                            blas = build_ray_blas(mesh.vertices, mesh.indices);
    std::array<RayInstanceInput, 2> instances{};
    for (unsigned i = 0; i < 2; ++i) {
        ASSERT_EQ(asset.instances[i].mesh, 0U);
        instances[i] = {blas, asset.instances[i].transform};
    }
    RayAcceleration cpu;
    cpu.set_instances(instances);
    // Sparse source vertices (0,0,1), (2,0,1), (0,1,1). In the engine's
    // handedness, the nested node spans (7,1,-15) to (11,4,-15) and
    // the reflected one spans (2,0,2) to (0,1,2). Ignore material coverage.
    for (unsigned i = 0; i < 2; ++i) {
        SCOPED_TRACE(i);
        RayQuery ray = i == 0 ? RayQuery{{8, 2.5F, 0}, {0, 0, -1}, 0, 16} : RayQuery{{1.5F, .5F, 0}, {0, 0, 1}, 0, 3};
        auto     hit = cpu.trace_nearest(ray);
        ASSERT_TRUE(hit);
        EXPECT_EQ(hit->instance, i);
        EXPECT_EQ(cpu.triangle(*hit).source_triangle, 0U);
        EXPECT_NEAR(hit->distance, i == 0 ? 15. : 2., 1e-5);
        EXPECT_NEAR(hit->barycentrics.x, .5, 1e-6);
        EXPECT_NEAR(hit->barycentrics.y, .25, 1e-6);
        EXPECT_TRUE(cpu.trace_any(ray));
        ray.maximum = i == 0 ? 14.F : 1.F;
        EXPECT_FALSE(cpu.trace_any(ray));
        ray.maximum = 16;
        ray.origin.x = i == 0 ? 10.5F : .25F;
        EXPECT_FALSE(cpu.trace_nearest(ray));
    }
}

TEST(AssetsGltfImport, NormalizeNodeRotations) {
    tajs::test::TestDirectory temp;
    auto const                file = std::filesystem::path(temp.path()) / L"rotation.gltf";
    auto                      doc = nlohmann::json::parse(
        make_json("{\"uri\":\"data:image/png;base64," + base64(png) + "\"}",
                  "{\"byteLength\":96,\"uri\":\"data:application/octet-stream;base64," + base64(geometry_bytes()) + "\"}"));
    // A scaled quarter-turn quaternion must not introduce shear or scale.
    doc["nodes"][0]["rotation"] = {0., 0., .7074, .7074};
    write(file, doc.dump());
    auto const  asset = tajs::assets::load_gltf(file);
    auto const& m = asset.instances.at(0).transform;
    EXPECT_NEAR(m._11, 0, 1e-6);
    EXPECT_NEAR(m._12, 2, 1e-6);
    EXPECT_NEAR(m._21, -3, 1e-6);
    EXPECT_NEAR(m._22, 0, 1e-6);
    EXPECT_NEAR(m._41, 5, 1e-6);
    EXPECT_NEAR(m._42, 3, 1e-6);
    EXPECT_FLOAT_EQ(asset.instances.at(1).transform._11, -1.F);
    EXPECT_FALSE(asset.diagnostics.empty());
    doc["nodes"][0]["rotation"] = {0, 0, 0, 0};
    write(file, doc.dump());
    EXPECT_THROW(static_cast<void>(tajs::assets::load_gltf(file)), std::runtime_error);
}

TEST(AssetsGltfImport, ExtensionTextureRequiresEffectiveUvSet) {
    tajs::test::TestDirectory temp;
    auto const                path = std::filesystem::path(temp.path()) / "film.gltf";
    auto document = nlohmann::json::parse(make_json(R"({"uri":"image.png"})", R"({"uri":"geometry.bin","byteLength":96})"));
    write(path.parent_path() / "geometry.bin", geometry_bytes());
    write(path.parent_path() / "image.png", png);
    document["extensionsUsed"].push_back("KHR_materials_iridescence");
    document["extensionsUsed"].push_back("KHR_texture_transform");
    auto& film = document["materials"][0]["extensions"]["KHR_materials_iridescence"];
    film["iridescenceFactor"] = 1.0F;
    film["iridescenceTexture"] = {{"index", 0}, {"texCoord", 1}};
    write(path, document.dump());
    auto const  imported = tajs::assets::load_gltf(path);
    auto const& binding = imported.material_sources.at(0).surface->iridescence_texture;
    ASSERT_TRUE(binding.image);
    EXPECT_EQ(binding.texcoord, 1U);

    // Both primitives expose only TEXCOORD_1. The transform overrides the otherwise valid set.
    film["iridescenceTexture"]["extensions"]["KHR_texture_transform"]["texCoord"] = 0;
    write(path, document.dump());
    EXPECT_THROW((void)tajs::assets::load_gltf(path), std::runtime_error);
}

TEST(AssetsGltfImport, Contracts) {
    tajs::test::TestDirectory   temp;
    const std::filesystem::path directory(temp.path());
    std::filesystem::create_directories(directory);
    const auto geometry = geometry_bytes();
    write(directory / L"caf\u00e9 buffer.bin", geometry);
    write(directory / L"caf\u00e9 image.png", png);

    const auto external = make_json(R"({"uri": "caf%C3%A9%20image.png"})", R"({"uri": "caf%C3%A9%20buffer.bin", "byteLength": 96})");
    write(directory / L"external.gltf", external);
    auto const external_asset = tajs::assets::load_gltf(directory / L"external.gltf");
    check_asset(external_asset);
    require(external_asset.images.at(0).name == "caf\u00e9 image" && external_asset.images.at(0).key == "index:0",
            "Unnamed external images use the decoded filename without changing reimport keys.");

    const auto inline_json = make_json("{\"uri\":\"data:image/png;base64," + base64(png) + "\"}",
                                       "{\"byteLength\":96,\"uri\":\"data:application/octet-stream;base64," + base64(geometry) + "\"}");
    write(directory / L"inline.gltf", inline_json);
    check_asset(tajs::assets::load_gltf(directory / L"inline.gltf"));
    auto packed_map = nlohmann::json::parse(inline_json);
    packed_map["materials"][0]["name"] = "Walnut";
    packed_map["materials"][0]["pbrMetallicRoughness"].erase("baseColorTexture");
    write(directory / L"packed.gltf", packed_map.dump());
    require(tajs::assets::load_gltf(directory / L"packed.gltf").images.at(0).name == "Walnut Metallic-roughness map",
            "Packed maps use a filename-safe material and channel name.");

    write(directory / L"embedded.glb", make_glb());
    auto const embedded_asset = tajs::assets::load_gltf(directory / L"embedded.glb");
    check_asset(embedded_asset);
    require(embedded_asset.images.at(0).name == "Material 1 Base color map" && embedded_asset.images.at(0).key == "index:0",
            "Unnamed embedded images use their first material and texture role.");

    check_material_extensions(directory, external);
    check_texture_filters(directory, external);
    check_scattering_extensions(directory, external);
    check_missing_texture_recovery(directory);
    check_extended_geometry(directory);
    check_compressed_geometry(directory);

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

    auto advanced = nlohmann::json::parse(external);
    advanced["extensionsUsed"] = {"KHR_materials_iridescence", "KHR_materials_anisotropy"};
    advanced["extensionsRequired"] = advanced["extensionsUsed"];
    advanced["materials"][0]["extensions"] = {
        {"KHR_materials_iridescence",
         {{"iridescenceFactor", .7F},
          {"iridescenceIor", 1.42F},
          {"iridescenceThicknessMinimum", 800.F},
          {"iridescenceThicknessMaximum", 40.F},
          {"iridescenceTexture", {{"index", 0}, {"texCoord", 1}}},
          {"iridescenceThicknessTexture", {{"index", 0}, {"texCoord", 1}}}}},
        {"KHR_materials_anisotropy",
         {{"anisotropyStrength", .85F}, {"anisotropyRotation", -.6F}, {"anisotropyTexture", {{"index", 0}, {"texCoord", 1}}}}}};
    write(directory / "advanced-materials.gltf", advanced.dump());
    auto const  advanced_asset = tajs::assets::load_gltf(directory / "advanced-materials.gltf");
    auto const& advanced_material = *advanced_asset.material_sources[0].surface;
    require(near(advanced_material.iridescence, .7F) && near(advanced_material.iridescence_ior, 1.42F) &&
                near(advanced_material.iridescence_thickness_min_nm, 800.F) && near(advanced_material.iridescence_thickness_max_nm, 40.F) &&
                near(advanced_material.anisotropy, .85F) && near(advanced_material.anisotropy_rotation, -.6F) &&
                advanced_material.iridescence_texture.image == advanced_material.base_color_texture.image &&
                advanced_material.iridescence_thickness_texture.texcoord == 1U && advanced_material.anisotropy_texture.image,
            "Required iridescence/anisotropy must preserve factors, reversed thickness endpoints, images and UV selection.");

    auto legacy = nlohmann::json::parse(external);
    legacy["extensionsUsed"] = {"KHR_materials_pbrSpecularGlossiness"};
    legacy["extensionsRequired"] = legacy["extensionsUsed"];
    legacy["materials"][0]["extensions"] = {{"KHR_materials_pbrSpecularGlossiness",
                                             {{"diffuseFactor", {.9F, .6F, .3F, .25F}},
                                              {"specularFactor", {.21F, .43F, .65F}},
                                              {"glossinessFactor", .8F},
                                              {"diffuseTexture", {{"index", 0}, {"texCoord", 1}}},
                                              {"specularGlossinessTexture", {{"index", 0}, {"texCoord", 1}}}}}};
    write(directory / "specular-glossiness.gltf", legacy.dump());
    auto const  legacy_asset = tajs::assets::load_gltf(directory / "specular-glossiness.gltf");
    auto const& legacy_material = *legacy_asset.material_sources[0].surface;
    require(legacy_material.specular_glossiness && near(legacy_material.base_color.x, .9F) && near(legacy_material.opacity, .25F) &&
                near(legacy_material.specular_color.y, .43F) && near(legacy_material.glossiness, .8F) && legacy_material.metallic == 0 &&
                near(legacy_material.roughness, .2F) && !legacy_material.metallic_roughness_texture.image &&
                legacy_material.specular_glossiness_texture.image == legacy_material.base_color_texture.image,
            "The archived workflow must retain measured colored F0 and glossiness instead of a metalness approximation.");
    advanced["materials"][0]["extensions"]["KHR_materials_iridescence"]["iridescenceIor"] = .5F;
    write(directory / "bad-film.gltf", advanced.dump());
    check_rejected(directory / "bad-film.gltf", "out-of-range");

    auto malformed = external;
    replace(malformed, "\"byteOffset\": 52", "\"byteOffset\": 18446744073709551600");
    write(directory / L"malformed.gltf", malformed);
    check_rejected(directory / L"malformed.gltf", "buffer view");

    auto unsupported = external;
    replace(unsupported, "\"scene\": 1", "\"extensionsRequired\": [\"TAJS_unsupported_required\"], \"scene\": 1");
    write(directory / L"unsupported.gltf", unsupported);
    check_rejected(directory / L"unsupported.gltf", "Required glTF extension is unsupported");
}

TEST(AssetsGltfImport, FileBackedImagesSurviveSourceReplacement) {
    tajs::test::TestDirectory temp;
    auto const                directory = std::filesystem::path(temp.path());
    std::filesystem::create_directories(directory);
    auto const image = directory / "image.png";
    auto const scene = directory / "scene.gltf";
    auto const geometry = geometry_bytes();
    write(directory / "geometry.bin", geometry);
    auto const json = make_json(R"({"uri":"image.png"})", R"({"uri":"geometry.bin","byteLength":96})");
    write(scene, json);
    Bytes original(png.begin(), png.end());
    original.resize((4U << 20) + 73U, 0x5a);
    write(image, original);
    auto const  asset = tajs::assets::load_gltf(scene);
    auto const& stored = asset.images.at(0).image;
    ASSERT_TRUE(stored);
    EXPECT_TRUE(stored->encoded.empty());
    write(image, png);
    std::filesystem::remove(scene);
    std::filesystem::remove(directory / "geometry.bin");
    EXPECT_TRUE(std::ranges::equal(stored->bytes(), original));
    EXPECT_EQ(tajs::assets::hash_asset_bytes(stored->bytes()), "16e6873da3dc4d84e02e8b3c919fd29d23b5274743315f442be44f2b72a133a9");
}

TEST(AssetsGltfImport, BlenderStreamRejectsAttributePastChunkEnd) {
    tajs::test::TestDirectory temp;
    auto const                path = std::filesystem::path(temp.path()) / "scene.tajsblend";
    std::filesystem::create_directories(path.parent_path());
    write(path, R"({"format":"tajs.blender.stream","version":1,"lights":[],"chunks":[12],"streams":[[0,4,1,3,false]]})");
    EXPECT_THROW(tajs::assets::load_blend_stream(path), std::invalid_argument);
}

TEST(AssetsGltfImport, ReconcileMaterialPinsAndSampler) {
    using namespace tajs::assets;
    MaterialAsset source{};
    source.surface.metallic = 0.5F;
    source.textures[0].texture = {1, 1};
    ImportReview     review{};
    ImportProvenance base{};
    auto             local = merge_import_material(nullptr, source, base, review, {}, {});
    local.textures[0].sampling.minification = TextureFilter::Nearest;
    AssetRecord      old{.id = new_asset_id(),
                         .name = "Paint",
                         .folder = {},
                         .source = "paint.gltf",
                         .source_key = "paint",
                         .payload = std::make_shared<AssetPayload>(local),
                         .import_provenance = base};
    ImportProvenance pinned{};
    auto const       key = "field:paint:metallic";
    local = merge_import_material(&old, source, pinned, review, {{key, "local"}}, {});
    ASSERT_FALSE(review.blocked());
    old.import_provenance = pinned;
    source.surface.metallic = 0.625F;
    source.textures[0].texture = {2, 2};
    ImportProvenance accepted{};
    review = {};
    merge_import_material(&old, source, accepted, review, {}, {});
    EXPECT_TRUE(review.blocked());
    review = {};
    local = merge_import_material(&old, source, accepted, review, {{key, "local"}}, {});
    ASSERT_FALSE(review.blocked());
    EXPECT_EQ(local.surface.metallic, 0.5F);
    EXPECT_EQ(local.textures[0].texture, source.textures[0].texture);
    EXPECT_EQ(local.textures[0].sampling.minification, TextureFilter::Nearest);
    old.payload = std::make_shared<AssetPayload>(local);
    old.import_provenance = accepted;
    review = {};
    auto const reset = merge_import_material(&old, source, accepted, review, {{key, "source"}}, {});
    EXPECT_FALSE(review.blocked());
    EXPECT_EQ(reset.surface.metallic, 0.625F);
}

TEST(AssetsGltfImport, OmittedImageRequiresFillDecision) {
    using namespace tajs::assets;
    ImportReview                     review{};
    ImportProvenance                 base{};
    std::array<std::string, 1> const missing{"base_color_texture"};
    auto                             local = merge_import_material(nullptr, {}, base, review, {}, missing);
    AssetRecord                      old{.id = new_asset_id(),
                                         .name = "Paint",
                                         .folder = {},
                                         .source = "paint.gltf",
                                         .source_key = "paint",
                                         .payload = std::make_shared<AssetPayload>(local),
                                         .import_provenance = base};
    MaterialAsset                    source{};
    source.textures[0].texture = {1, 1};
    review = {};
    merge_import_material(&old, source, base, review, {}, {});
    EXPECT_TRUE(review.blocked());
    review = {};
    auto const filled = merge_import_material(&old, source, base, review, {{"field:paint:base_color_texture", "source"}}, {});
    EXPECT_FALSE(review.blocked());
    EXPECT_EQ(filled.textures[0].texture, source.textures[0].texture);
}

TEST(AssetsGltfImport, DatabasePinsEqualAssignmentAndResetsAcceptedSource) {
    using namespace tajs::assets;
    AssetDatabase    assets;
    ImportReview     review{};
    ImportProvenance provenance{.group = new_asset_id(), .importer = "gltf", .fingerprint = {}, .original_source = "paint.gltf"};
    MaterialAsset    source{};
    source.surface.metallic = 0.5F;
    auto       local = merge_import_material(nullptr, source, provenance, review, {}, {});
    auto const id = assets.create("Paint", local, {}, "paint.gltf", "paint", provenance);
    EXPECT_TRUE(assets.set_material_parameter(id, "metallic", "0.5"));
    source.surface.metallic = 0.625F;
    merge_import_material(assets.find(id), source, provenance, review, {}, {});
    EXPECT_TRUE(review.blocked());
    review = {};
    local = merge_import_material(assets.find(id), source, provenance, review, {{"field:paint:metallic", "local"}}, {});
    ASSERT_FALSE(review.blocked());
    assets.replace(id, local);
    assets.set_import_source(id, "paint.gltf", provenance);
    EXPECT_TRUE(assets.set_material_parameter(id, "metallic", std::nullopt));
    EXPECT_EQ(assets.find(id)->get<MaterialAsset>()->surface.metallic, 0.625F);
    source.surface.metallic = 0.875F;
    auto const updated = merge_import_material(assets.find(id), source, provenance, review, {}, {});
    EXPECT_FALSE(review.blocked());
    EXPECT_EQ(updated.surface.metallic, 0.875F);
}

TEST(AssetsGltfImport, ExplicitClearSurvivesMissingImageAndResetRestoresBinding) {
    using namespace tajs::assets;
    AssetDatabase    assets;
    auto const       image = std::make_shared<ImageAsset const>(ImageAsset{Bytes(png.begin(), png.end())});
    auto const       texture = assets.create("Albedo", Texture2DAsset{.image = image});
    ImportReview     review{};
    ImportProvenance provenance{.group = new_asset_id(), .importer = "gltf", .fingerprint = {}, .original_source = "paint.gltf"};
    MaterialAsset    source{};
    source.textures[0].texture = texture;
    source.textures[0].texcoord = 1;
    auto       local = merge_import_material(nullptr, source, provenance, review, {}, {});
    auto const id = assets.create("Paint", local, {}, "paint.gltf", "paint", provenance);
    assets.set_material_texture(id, "base_color_texture", AssetTextureBinding{});
    std::array<std::string, 1> const missing{"base_color_texture"};
    auto const                       retained = merge_import_material(assets.find(id), {}, provenance, review, {}, missing);
    EXPECT_FALSE(review.blocked());
    EXPECT_FALSE(retained.textures[0].texture);
    assets.set_import_source(id, "paint.gltf", provenance);
    auto const repaired = merge_import_material(assets.find(id), source, provenance, review, {}, {});
    EXPECT_FALSE(review.blocked());
    EXPECT_FALSE(repaired.textures[0].texture);
    assets.set_material_texture(id, "base_color_texture", std::nullopt);
    EXPECT_EQ(assets.find(id)->get<MaterialAsset>()->textures[0], source.textures[0]);
}

TEST(AssetsGltfImport, IncompleteShaderBakeCannotClearOrReplaceSavedBinding) {
    using namespace tajs::assets;
    MaterialAsset source{};
    source.textures[0].texture = {1, 1};
    ImportReview                     review{};
    ImportProvenance                 base{};
    auto                             local = merge_import_material(nullptr, source, base, review, {}, {});
    AssetRecord                      old{.id = new_asset_id(),
                                         .name = "Paint",
                                         .folder = {},
                                         .source = "paint.blend",
                                         .source_key = "paint",
                                         .payload = std::make_shared<AssetPayload>(local),
                                         .import_provenance = base};
    std::array<std::string, 1> const missing{"*"};
    source.textures[0].texture = {2, 2};
    auto const retained = merge_import_material(&old, source, base, review, {}, missing);
    EXPECT_TRUE(review.blocked());
    EXPECT_EQ(retained.textures[0].texture, local.textures[0].texture);
    EXPECT_EQ(review.rows.size(), 1U);
}

TEST(AssetsGltfImport, BlenderStreamKeepsOmissionsOnTheirSourceMaterial) {
    tajs::test::TestDirectory temp;
    auto const                path = std::filesystem::path(temp.path()) / "scene.tajsblend";
    std::filesystem::create_directories(path.parent_path());
    std::array<float, 9> const vertices{0, 0, 0, 1, 0, 0, 0, 1, 0};
    write(path.parent_path() / "geometry-0.tbc", std::span(reinterpret_cast<std::uint8_t const*>(vertices.data()), sizeof(vertices)));
    write(path, R"({"format":"tajs.blender.stream","version":1,"lights":[],"chunks":[36],"streams":[[0,0,3,3,false]],
        "objects":[{"mesh":0}],"roots":[0],"images":[],"materials":[{"name":"Paint","tajsOmittedBindings":["normal_texture"]},{"name":"Glass"}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":1},{"attributes":{"POSITION":0},"material":0}]}]})");
    auto const model = tajs::assets::load_blend_stream(path);
    ASSERT_EQ(model.material_sources.size(), 2U);
    EXPECT_TRUE(model.material_sources[0].missing_bindings.empty());
    EXPECT_EQ(model.material_sources[1].missing_bindings, std::vector<std::string>{"normal_texture"});
}
