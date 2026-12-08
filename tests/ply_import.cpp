#include "engine/assets/ply.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
void require(bool condition, char const* message) {
    if (!condition)
        throw std::runtime_error(message);
}
auto bytes(std::string_view text) { return std::span(reinterpret_cast<std::uint8_t const*>(text.data()), text.size()); }
void collapsed_triangles() {
    auto const mesh =
        tajs::assets::decode_ply(bytes("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
                                       "element face 3\nproperty list uchar int vertex_indices\nend_header\n"
                                       "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n3 0 0 1\n3 0 0 0\n"));
    require(mesh.indices == std::vector<std::uint32_t>{0, 1, 2, 0, 0, 1, 0, 0, 0},
            "Legal zero-area triangles must retain their original source indices.");
    auto const translated =
        tajs::assets::decode_ply(bytes("ply\nformat ascii 1.0\nelement vertex 4\nproperty float x\nproperty float y\nproperty float z\n"
                                       "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
                                       "1000000 1000000 0\n1000001 1000000 0\n1000001 1000001 0\n1000000 1000001 0\n4 0 1 2 3\n"));
    require(translated.indices.size() == 6, "Polygon triangulation must be invariant under a large source translation.");
}
std::string binary(bool big, bool bad_position) {
    std::string data = std::string("ply\nformat ") + (big ? "binary_big_endian" : "binary_little_endian") +
                       " 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
                       "property float nx\nproperty float ny\nproperty float nz\nproperty float confidence\n"
                       "element face 1\nproperty list uchar int vertex_indices\nend_header\n";
    auto const  append = [&](auto value) {
        auto raw = std::bit_cast<std::array<char, sizeof(value)>>(value);
        if (big != (std::endian::native == std::endian::big))
            std::ranges::reverse(raw);
        data.append(raw.data(), raw.size());
    };
    auto const                                nan = std::numeric_limits<float>::quiet_NaN();
    std::array<std::array<float, 7>, 3> const vertices{
        {{bad_position ? nan : 0.F, 0, 0, nan, 1, 0, nan}, {1, 0, 0, 0, 0, 1, nan}, {0, 1, 0, 0, 0, 1, nan}}};
    for (auto const& vertex : vertices)
        for (auto value : vertex)
            append(value);
    append(std::uint8_t{3});
    for (std::int32_t i = 0; i < 3; ++i)
        append(i);
    return data;
}
void optional_normals() {
    for (bool big : {false, true}) {
        auto const mesh = tajs::assets::decode_ply(bytes(binary(big, false)));
        auto const normal = mesh.vertices[0].normal;
        require(normal.x == 0 && normal.y == 0 && normal.z == 0,
                "An invalid optional normal must be marked wholly missing for geometric reconstruction.");
        require(mesh.vertices[1].normal.z == 1 && mesh.vertices[2].normal.z == 1,
                "Valid authored normals must survive neighboring invalid normals.");
        bool rejected = false;
        try {
            static_cast<void>(tajs::assets::decode_ply(bytes(binary(big, true))));
        } catch (std::invalid_argument const&) {
            rejected = true;
        }
        require(rejected, "Invalid positions must still be rejected before native geometry publication.");
    }
}
} // namespace

int main() try {
    collapsed_triangles();
    optional_normals();
    std::cout << "PLY collapsed triangles, stable polygons, optional normal recovery, and strict positions passed.\n";
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
