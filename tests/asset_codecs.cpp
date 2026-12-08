#include "engine/assets/gltf_codecs.h"
#include "engine/platform/texture_container.h"
#include "tests/fixtures/gltf_codec_fixtures.h"
#include "thirdparty/cgltf/cgltf.h"
#include "thirdparty/meshoptimizer/src/meshoptimizer.h"
#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <initializer_list>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;
using Data = std::unique_ptr<cgltf_data, decltype(&cgltf_free)>;
using Json = nlohmann::json;

void require(bool const condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Operation> void rejects(Operation operation, char const* message) {
    try {
        operation();
    } catch (std::exception const&) {
        return;
    }
    throw std::runtime_error(message);
}

Data parse(std::string_view const text) {
    cgltf_options options{};
    cgltf_data*   result{};
    require(cgltf_parse(&options, text.data(), text.size(), &result) == cgltf_result_success, "Codec fixture did not parse.");
    return Data(result, &cgltf_free);
}

void check_draco() {
    auto  data = parse(R"({"asset":{"version":"2.0"},
        "extensionsUsed":["KHR_draco_mesh_compression"],"extensionsRequired":["KHR_draco_mesh_compression"],
        "buffers":[{"byteLength":124}],"bufferViews":[{"buffer":0,"byteLength":99},
            {"buffer":0,"byteOffset":100,"byteLength":24}],
        "accessors":[{"componentType":5126,"count":3,"type":"VEC3"},
            {"componentType":5121,"count":3,"type":"VEC4","normalized":true},
            {"componentType":5123,"count":3,"type":"SCALAR"},
            {"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"COLOR_0":1,"TEXCOORD_0":3},"indices":2,
            "extensions":{"KHR_draco_mesh_compression":{"bufferView":0,"attributes":{"POSITION":42,"COLOR_0":99}}}}]}]})");
    Bytes bytes(tajs::test::draco_triangle_id42.begin(), tajs::test::draco_triangle_id42.end());
    bytes.resize(124U);
    constexpr std::array uv{0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F};
    std::memcpy(bytes.data() + 100U, uv.data(), sizeof(uv));
    data->buffers[0].data = bytes.data();
    auto const& original = data->meshes[0].primitives[0];
    require(original.attributes[0].data == &data->accessors[0] &&
                reinterpret_cast<std::uintptr_t>(original.draco_mesh_compression.attributes[0].data) == 43U,
            "Draco unique IDs must not be fixed up as glTF accessor pointers.");
    tajs::assets::DecodedGltfPrimitive const decoded(original, 4096U);
    auto const&                              primitive = decoded.get();
    auto const*                              positions = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
    auto const*                              colors = cgltf_find_accessor(&primitive, cgltf_attribute_type_color, 0);
    auto const*                              texcoords = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 0);
    std::array<float, 4>                     value{};
    require(positions && cgltf_accessor_read_float(positions, 1U, value.data(), value.size()) && value[0] == 2 && value[2] == 1,
            "Draco decompression lost a position or its declared component layout.");
    require(colors && cgltf_accessor_read_float(colors, 1U, value.data(), value.size()) && value[1] == 1 &&
                std::abs(value[3] - 128.0F / 255.0F) < 0.0001F,
            "Draco integer color attributes must respect the glTF normalized flag.");
    require(texcoords == &data->accessors[3] && cgltf_accessor_read_float(texcoords, 2U, value.data(), value.size()) && value[0] == 0 &&
                value[1] == 1 && cgltf_accessor_read_index(primitive.indices, 2U) == 2U,
            "Draco decoding must retain uncompressed attributes and decode the triangle stream.");
    data->accessors[0].count = 4U;
    rejects([&] { tajs::assets::DecodedGltfPrimitive invalid(original, 4096U); }, "Mismatched Draco accessor counts were accepted.");
    data->accessors[0].count = 3U;
    rejects([&] { tajs::assets::DecodedGltfPrimitive invalid(original, 16U); }, "The Draco payload budget was ignored.");
}

void check_meshopt(std::string_view const extension, int const version) {
    constexpr std::array              vertices{0.0F, 0.0F, 1.0F, 2.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F};
    constexpr std::array<unsigned, 3> indices{0U, 1U, 2U};
    meshopt_encodeVertexVersion(version);
    Bytes vertex_stream(meshopt_encodeVertexBufferBound(3U, 12U));
    vertex_stream.resize(meshopt_encodeVertexBuffer(vertex_stream.data(), vertex_stream.size(), vertices.data(), 3U, 12U));
    Bytes index_stream(meshopt_encodeIndexBufferBound(3U, 3U));
    index_stream.resize(meshopt_encodeIndexBuffer(index_stream.data(), index_stream.size(), indices.data(), indices.size()));
    require(!vertex_stream.empty() && !index_stream.empty(), "Could not encode meshopt test streams.");
    Bytes bytes = vertex_stream;
    bytes.insert(bytes.end(), index_stream.begin(), index_stream.end());
    Json document{
        {"asset", {{"version", "2.0"}}},
        {"buffers",
         Json::array({{{"byteLength", bytes.size()}}, {{"byteLength", 42U}, {"extensions", {{extension, {{"fallback", true}}}}}}})},
        {"bufferViews",
         Json::array(
             {{{"buffer", 1U},
               {"byteLength", 36U},
               {"byteStride", 12U},
               {"extensions",
                {{extension,
                  {{"buffer", 0U}, {"byteLength", vertex_stream.size()}, {"byteStride", 12U}, {"count", 3U}, {"mode", "ATTRIBUTES"}}}}}},
              {{"buffer", 1U},
               {"byteOffset", 36U},
               {"byteLength", 6U},
               {"extensions",
                {{extension,
                  {{"buffer", 0U},
                   {"byteOffset", vertex_stream.size()},
                   {"byteLength", index_stream.size()},
                   {"byteStride", 2U},
                   {"count", 3U},
                   {"mode", "TRIANGLES"}}}}}}})}};
    auto data = parse(document.dump());
    data->buffers[0].data = bytes.data();
    require(tajs::assets::gltf_compression_fallback(data->buffers[1]), "Meshopt virtual fallback buffers must be recognized.");
    tajs::assets::decode_gltf_buffer_views(*data, 4096U);
    require(std::memcmp(data->buffer_views[0].data, vertices.data(), sizeof(vertices)) == 0,
            "Meshopt vertex data did not reconstruct its exact source layout.");
    constexpr std::array<std::uint16_t, 3> expected{0, 1, 2};
    require(std::memcmp(data->buffer_views[1].data, expected.data(), sizeof(expected)) == 0,
            "Meshopt triangle data did not reconstruct 16-bit indices.");
    auto invalid = parse(document.dump());
    invalid->buffers[0].data = bytes.data();
    rejects([&] { tajs::assets::decode_gltf_buffer_views(*invalid, 41U); }, "The meshopt expansion budget was ignored.");
    bytes[0] = 0U;
    invalid = parse(document.dump());
    invalid->buffers[0].data = bytes.data();
    rejects([&] { tajs::assets::decode_gltf_buffer_views(*invalid, 4096U); }, "Malformed meshopt headers were accepted.");
}

void check_texture(std::span<std::uint8_t const> const bytes, unsigned const side) {
    auto const extent = tajs::platform::compressed_texture_dimensions(bytes);
    auto const image = tajs::platform::decode_compressed_texture(bytes);
    require(extent.width == side && extent.height == side && image.width == side && image.height == side,
            "Compressed texture dimensions changed during decoding.");
    constexpr std::array<std::array<std::uint8_t, 4>, 4> colors{{{255, 0, 0, 255}, {0, 255, 0, 128}, {0, 0, 255, 64}, {255, 255, 255, 32}}};
    for (unsigned y = 0U; y < side; ++y) {
        for (unsigned x = 0U; x < side; ++x) {
            auto const& expected = colors[(y >= side / 2U ? 2U : 0U) + (x >= side / 2U ? 1U : 0U)];
            auto const* actual = image.pixels.data() + (y * side + x) * 4U;
            require(std::equal(expected.begin(), expected.end(), actual), "Decoded RGBA channels, alpha, or top-down orientation changed.");
        }
    }
    rejects([&] { static_cast<void>(tajs::platform::decode_compressed_texture(bytes.first(bytes.size() / 2U))); },
            "A truncated compressed image was accepted.");
}

Bytes ktx2_metadata(std::span<std::uint8_t const> encoded, std::initializer_list<std::pair<std::string_view, std::string_view>> metadata) {
    auto const word = [&](std::size_t offset) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i)
            value |= std::uint32_t(encoded[offset + i]) << (i * 8U);
        return value;
    };
    require(word(40) == 1 && word(56) == 0 && word(60) == 0 && word(84) == 0,
            "The authored KTX metadata fixture needs one level and no existing key/value data.");
    auto const payload = word(80);
    Bytes      result(encoded.begin(), encoded.begin() + word(48) + word(52));
    auto const write = [&](std::size_t offset, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            result[offset + i] = static_cast<std::uint8_t>(value >> (i * 8U));
    };
    auto const start = static_cast<std::uint32_t>(result.size());
    for (auto const& [key, value] : metadata) {
        auto const offset = result.size();
        result.resize(offset + 4U);
        write(offset, static_cast<std::uint32_t>(key.size() + 1U + value.size()));
        result.insert(result.end(), key.begin(), key.end());
        result.push_back(0);
        result.insert(result.end(), value.begin(), value.end());
        while (result.size() % 4U != 0U)
            result.push_back(0);
    }
    write(56, start);
    write(60, static_cast<std::uint32_t>(result.size()) - start);
    while (result.size() % 16U != 0U)
        result.push_back(0);
    write(80, static_cast<std::uint32_t>(result.size()));
    result.insert(result.end(), encoded.begin() + payload, encoded.end());
    return result;
}

void check_ktx2_metadata(std::span<std::uint8_t const> encoded) {
    using namespace std::literals;
    auto const original = tajs::platform::decode_compressed_texture(encoded);
    for (auto const orientation : {"rd"sv, "rd\0"sv, "ru"sv, "ru\0"sv, "ld"sv, "ld\0"sv, "lu"sv, "lu\0"sv}) {
        auto const bytes = ktx2_metadata(encoded, {{"KTXorientation", orientation}});
        auto const image = tajs::platform::decode_compressed_texture(bytes);
        for (unsigned y = 0; y < image.height; ++y) {
            for (unsigned x = 0; x < image.width; ++x) {
                auto const sx = orientation[0] == 'l' ? image.width - x - 1U : x;
                auto const sy = orientation[1] == 'u' ? image.height - y - 1U : y;
                auto const source = (std::size_t(sy) * image.width + sx) * 4U;
                auto const target = (std::size_t(y) * image.width + x) * 4U;
                require(std::equal(original.pixels.begin() + source, original.pixels.begin() + source + 4U, image.pixels.begin() + target),
                        "KTX2 string terminators must not change or discard the declared horizontal/vertical orientation.");
            }
        }
    }
    constexpr std::array swizzles{std::pair{"rgba"sv, std::array{0U, 1U, 2U, 3U}}, std::pair{"rgba\0"sv, std::array{0U, 1U, 2U, 3U}},
                                  std::pair{"bgra\0"sv, std::array{2U, 1U, 0U, 3U}}, std::pair{"rrr1\0"sv, std::array{0U, 0U, 0U, 5U}},
                                  std::pair{"01ra"sv, std::array{4U, 5U, 0U, 3U}}};
    for (auto const& [swizzle, channels] : swizzles) {
        auto const bytes = ktx2_metadata(encoded, {{"KTXorientation", "rd\0"sv}, {"KTXswizzle", swizzle}});
        auto const image = tajs::platform::decode_compressed_texture(bytes);
        for (std::size_t pixel = 0; pixel < image.pixels.size(); pixel += 4U) {
            std::array<std::uint8_t, 6> const expected{
                original.pixels[pixel], original.pixels[pixel + 1U], original.pixels[pixel + 2U], original.pixels[pixel + 3U], 0, 255};
            for (unsigned channel = 0; channel < 4; ++channel)
                require(image.pixels[pixel + channel] == expected[channels[channel]],
                        "KTX2 swizzles must preserve alpha, channel remapping and explicit zero/one channels.");
        }
    }
    for (auto const orientation : {""sv, "r"sv, "rx"sv, "rdi"sv, "rdjunk"sv, "rd\0junk"sv, "r\0d"sv, "rd\0\0"sv}) {
        auto const bytes = ktx2_metadata(encoded, {{"KTXorientation", orientation}});
        rejects([&] { static_cast<void>(tajs::platform::decode_compressed_texture(bytes)); },
                "Malformed KTX2 orientation or embedded/trailing data was silently accepted.");
    }
    for (auto const swizzle : {"rgb"sv, "rgbx"sv, "rgba\0junk"sv, "rg\0a"sv, "rgba\0\0"sv}) {
        auto const bytes = ktx2_metadata(encoded, {{"KTXswizzle", swizzle}});
        rejects([&] { static_cast<void>(tajs::platform::decode_compressed_texture(bytes)); },
                "Malformed KTX2 swizzle or embedded/trailing data was silently accepted.");
    }
}
} // namespace

int main() {
    try {
        check_draco();
        check_meshopt("EXT_meshopt_compression", 0);
        check_meshopt("KHR_meshopt_compression", 1);
        check_texture(tajs::test::webp_rgba, 2U);
        check_texture(tajs::test::ktx2_uastc_rgba, 8U);
        check_texture(tajs::test::ktx2_uastc_zstd_rgba, 8U);
        check_ktx2_metadata(tajs::test::ktx2_uastc_rgba);
        check_ktx2_metadata(tajs::test::ktx2_uastc_zstd_rgba);
        std::cout << "Geometry and texture codec contracts passed.\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
