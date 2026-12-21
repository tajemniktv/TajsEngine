#pragma once

#include "tests/support/assertions.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::test {

inline void write_canonical_gltf(std::filesystem::path const& source, bool authored_tangents = false) {
    using Bytes = std::vector<char>;
    auto const append = [](Bytes& output, auto const& values) {
        auto const  bytes = std::as_bytes(std::span(values));
        auto const* data = reinterpret_cast<char const*>(bytes.data());
        output.insert(output.end(), data, data + bytes.size());
    };
    auto const write = [](std::filesystem::path const& path, std::span<char const> bytes) {
        std::ofstream file(path, std::ios::binary);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        file.close();
        require(file.good(), "Could not write canonical glTF fixture.");
    };
    // Counterclockwise ABC and ACD share the diagonal A-C. Both use that
    // diagonal in UV0, but the triangles occupy the same side of it in UV0.
    Bytes data;
    append(data, std::array{-1.F, -1.F, 0.F, 1.F, -1.F, 0.F, 1.F, 1.F, 0.F, -1.F, 1.F, 0.F});
    append(data, std::array{0.F, 0.F, 1.F, 0.F, 0.F, 1.F, 0.F, 0.F, 1.F, 0.F, 0.F, 1.F});
    append(data, std::array{0.F, 0.F, 1.F, 0.F, 1.F, 1.F, 1.F, 0.F});
    append(data, std::array{.125F, .25F, .75F, .25F, .75F, .875F, .125F, .875F});
    append(data, std::array{1.F, 1.F, 1.F, .25F, 1.F, 1.F, 1.F, 1.F, 1.F, 1.F, 1.F, .75F, 1.F, 1.F, 1.F, 0.F});
    append(data, std::array<std::uint8_t, 16>{0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0});
    append(data, std::array{.75F, .25F, 0.F, 0.F, .25F, .75F, 0.F, 0.F, .5F, .5F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F});
    append(data, std::array<std::uint16_t, 6>{0, 1, 2, 0, 2, 3});
    // POSITION delta, key times, joint 1 translations, mesh weights.
    append(data, std::array{0.F, 0.F, 1.F, .5F, 0.F, 0.F, 0.F, 0.F, -1.F, -.5F, 0.F, 0.F});
    append(data, std::array{0.F, 1.F});
    append(data, std::array{1.F, 0.F, 0.F, 3.F, 0.F, 0.F});
    append(data, std::array{0.F, .5F});
    // Inverse bind matrices. Joint 1's bind translation is +1 on X.
    append(data, std::array{1.F, 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 0.F, 1.F});
    append(data, std::array{1.F, 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, -1.F, 0.F, 0.F, 1.F});
    require(data.size() == 532, "Canonical glTF stream offsets changed.");
    if (authored_tangents) {
        append(data, std::array{-1.F, 0.F, 0.F, -1.F, -1.F, 0.F, 0.F, -1.F, -1.F, 0.F, 0.F, -1.F, -1.F, 0.F, 0.F, -1.F});
    }

    std::string json = R"({
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0, 1]}],
        "nodes": [
            {"name": "Chart", "mesh": 0, "skin": 0},
            {"name": "Fixed joint", "children": [2]},
            {"name": "Moving joint", "translation": [1, 0, 0]}
        ],
        "meshes": [{"name": "Mirrored chart", "weights": [0], "primitives": [{
            "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2, "TEXCOORD_1": 3,
                           "COLOR_0": 4, "JOINTS_0": 5, "WEIGHTS_0": 6TANGENT_ATTRIBUTE},
            "indices": 7, "material": 0, "targets": [{"POSITION": 8}]
        }]}],
        "materials": [{"name": "Vertex alpha", "alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": true}],
        "skins": [{"joints": [1, 2], "skeleton": 1, "inverseBindMatrices": 12}],
        "animations": [{"name": "Chart pose", "samplers": [{"input": 9, "output": 10}, {"input": 9, "output": 11}],
            "channels": [{"sampler": 0, "target": {"node": 2, "path": "translation"}},
                         {"sampler": 1, "target": {"node": 0, "path": "weights"}}]}],
        "buffers": [{"byteLength": BUFFER_LENGTHBUFFER_URI}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": 0,   "byteLength": 48},
            {"buffer": 0, "byteOffset": 48,  "byteLength": 48},
            {"buffer": 0, "byteOffset": 96,  "byteLength": 32},
            {"buffer": 0, "byteOffset": 128, "byteLength": 32},
            {"buffer": 0, "byteOffset": 160, "byteLength": 64},
            {"buffer": 0, "byteOffset": 224, "byteLength": 16},
            {"buffer": 0, "byteOffset": 240, "byteLength": 64},
            {"buffer": 0, "byteOffset": 304, "byteLength": 12},
            {"buffer": 0, "byteOffset": 316, "byteLength": 48},
            {"buffer": 0, "byteOffset": 364, "byteLength": 8},
            {"buffer": 0, "byteOffset": 372, "byteLength": 24},
            {"buffer": 0, "byteOffset": 396, "byteLength": 8},
            {"buffer": 0, "byteOffset": 404, "byteLength": 128}TANGENT_VIEW
        ],
        "accessors": [
            {"bufferView": 0,  "componentType": 5126, "count": 4, "type": "VEC3", "min": [-1,-1,0], "max": [1,1,0]},
            {"bufferView": 1,  "componentType": 5126, "count": 4, "type": "VEC3"},
            {"bufferView": 2,  "componentType": 5126, "count": 4, "type": "VEC2"},
            {"bufferView": 3,  "componentType": 5126, "count": 4, "type": "VEC2"},
            {"bufferView": 4,  "componentType": 5126, "count": 4, "type": "VEC4"},
            {"bufferView": 5,  "componentType": 5121, "count": 4, "type": "VEC4"},
            {"bufferView": 6,  "componentType": 5126, "count": 4, "type": "VEC4"},
            {"bufferView": 7,  "componentType": 5123, "count": 6, "type": "SCALAR"},
            {"bufferView": 8,  "componentType": 5126, "count": 4, "type": "VEC3", "min": [-0.5,0,-1], "max": [0.5,0,1]},
            {"bufferView": 9,  "componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [1]},
            {"bufferView": 10, "componentType": 5126, "count": 2, "type": "VEC3"},
            {"bufferView": 11, "componentType": 5126, "count": 2, "type": "SCALAR"},
            {"bufferView": 12, "componentType": 5126, "count": 2, "type": "MAT4"}TANGENT_ACCESSOR
        ]
    })";
    auto const  substitute = [&](std::string_view token, std::string_view value) { json.replace(json.find(token), token.size(), value); };
    bool const  glb = source.extension() == ".glb";
    substitute("BUFFER_LENGTH", std::to_string(data.size()));
    substitute("BUFFER_URI", glb ? "" : R"(, "uri": "chart.bin")");
    substitute("TANGENT_ATTRIBUTE", authored_tangents ? R"(, "TANGENT": 13)" : "");
    substitute("TANGENT_VIEW", authored_tangents ? R"(, {"buffer": 0, "byteOffset": 532, "byteLength": 64})" : "");
    substitute("TANGENT_ACCESSOR", authored_tangents ? R"(, {"bufferView": 13, "componentType": 5126, "count": 4, "type": "VEC4"})" : "");
    std::filesystem::create_directories(source.parent_path());
    if (!glb) {
        write(source, std::span(json.data(), json.size()));
        write(source.parent_path() / "chart.bin", data);
        return;
    }
    while (json.size() % 4 != 0) {
        json += ' ';
    }
    Bytes      container;
    auto const size = static_cast<std::uint32_t>(28 + json.size() + data.size());
    append(container, std::array<std::uint32_t, 5>{0x46546c67, 2, size, static_cast<std::uint32_t>(json.size()), 0x4e4f534a});
    container.insert(container.end(), json.begin(), json.end());
    append(container, std::array<std::uint32_t, 2>{static_cast<std::uint32_t>(data.size()), 0x004e4942});
    container.insert(container.end(), data.begin(), data.end());
    write(source, container);
}

} // namespace tajs::test
