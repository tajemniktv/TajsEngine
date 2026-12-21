#include "engine/assets/canonical_mesh_codec.h"

#include "engine/assets/canonical_mesh.h"

#include <array>
#include <bit>
#include <cstddef>
#include <istream>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <vector>

namespace tajs::assets {
namespace {
static_assert(std::endian::native == std::endian::little && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559);

constexpr std::uint32_t magic = 0x4d434a54U; // TJCM
constexpr std::uint32_t version = 1U;
// Each record is composed of 32-bit little-endian words. Fields are listed
// explicitly below so no C++ struct layout or padding enters the format.
constexpr std::array record_words{4U, 12U, 5U, 4U, 4U};
using RecordCounts = std::array<std::uint32_t, record_words.size()>;
constexpr auto header_size = (2U + record_words.size()) * sizeof(std::uint32_t);

std::uint32_t checked_count(std::size_t count) {
    if (count > UINT32_MAX) {
        throw std::length_error("A native canonical mesh count is too large.");
    }
    return static_cast<std::uint32_t>(count);
}

RecordCounts record_counts(CanonicalMesh const& mesh) {
    return {checked_count(mesh.points.size()), checked_count(mesh.corners.size()), checked_count(mesh.faces.size()),
            checked_count(mesh.triangles.size()), checked_count(mesh.sections.size())};
}

std::uint64_t bulk_size(RecordCounts const& counts) {
    std::uint64_t size = header_size;
    for (std::size_t index = 0; index < counts.size(); ++index) {
        size += static_cast<std::uint64_t>(counts[index]) * record_words[index] * sizeof(std::uint32_t);
    }
    return size;
}

template <std::size_t Size> void write_words(std::ostream& output, std::array<std::uint32_t, Size> const& words) {
    if (!output.write(reinterpret_cast<char const*>(words.data()), static_cast<std::streamsize>(Size * sizeof(std::uint32_t)))) {
        throw std::runtime_error("Could not write native canonical mesh data.");
    }
}

template <std::size_t Size> std::array<std::uint32_t, Size> read_words(std::istream& input) {
    std::array<std::uint32_t, Size> words{};
    if (!input.read(reinterpret_cast<char*>(words.data()), static_cast<std::streamsize>(Size * sizeof(std::uint32_t)))) {
        throw std::runtime_error("Truncated native canonical mesh data.");
    }
    return words;
}

std::uint32_t float_word(float value) { return std::bit_cast<std::uint32_t>(value); }
float word_float(std::uint32_t word) { return std::bit_cast<float>(word); }
} // namespace

std::uint64_t canonical_mesh_bulk_size(CanonicalMesh const& mesh) {
    auto const size = bulk_size(record_counts(mesh));
    if (size > UINT32_MAX) {
        throw std::length_error("A native canonical mesh payload is too large.");
    }
    return size;
}

void write_canonical_mesh_bulk(std::ostream& output, CanonicalMesh const& mesh) {
    static_cast<void>(canonical_mesh_bulk_size(mesh));
    write_words(output, std::array{magic, version});
    write_words(output, record_counts(mesh));
    for (auto const& point : mesh.points) {
        write_words(output, std::array{float_word(point.position.x), float_word(point.position.y), float_word(point.position.z),
                                       point.source_point});
    }
    for (auto const& corner : mesh.corners) {
        write_words(output, std::array{corner.point, corner.source_uv, corner.source_normal, float_word(corner.normal.x),
                                       float_word(corner.normal.y), float_word(corner.normal.z), float_word(corner.source_uv_value.x),
                                       float_word(corner.source_uv_value.y), float_word(corner.uv.x), float_word(corner.uv.y),
                                       float_word(corner.uv1.x), float_word(corner.uv1.y)});
    }
    for (auto const& face : mesh.faces) {
        write_words(output, std::array{face.first_corner, face.corner_count, face.source_face, face.smoothing, face.section});
    }
    for (auto const& triangle : mesh.triangles) {
        write_words(output, std::array{triangle.face, triangle.corners[0], triangle.corners[1], triangle.corners[2]});
    }
    for (auto const& section : mesh.sections) {
        write_words(output, std::array{section.first_triangle, section.triangle_count, section.texcoord_mask, section.tangent_texcoord});
    }
}

CanonicalMesh read_canonical_mesh_bulk(std::istream& input, std::uint64_t size) {
    if (size < header_size || size > UINT32_MAX) {
        throw std::runtime_error("Invalid native canonical mesh payload size.");
    }
    auto const [tag, stored_version] = read_words<2U>(input);
    if (tag != magic || stored_version != version) {
        throw std::runtime_error("Unsupported native canonical mesh bulk format.");
    }
    auto const counts = read_words<record_words.size()>(input);
    if (bulk_size(counts) != size) {
        throw std::runtime_error("Native canonical mesh record counts do not match the payload size.");
    }

    auto const [point_total, corner_total, face_total, triangle_total, section_total] = counts;
    CanonicalMesh result{.points = std::vector<CanonicalPoint>(point_total),
                         .corners = std::vector<CanonicalCorner>(corner_total),
                         .faces = std::vector<CanonicalFace>(face_total),
                         .triangles = std::vector<CanonicalTriangle>(triangle_total),
                         .sections = std::vector<CanonicalSection>(section_total)};
    for (auto& point : result.points) {
        auto const [x, y, z, source_point] = read_words<record_words[0]>(input);
        point = {.position = {word_float(x), word_float(y), word_float(z)}, .source_point = source_point};
    }
    for (auto& corner : result.corners) {
        auto const [point, source_uv, source_normal, nx, ny, nz, source_u, source_v, u, v, u1, v1] = read_words<record_words[1]>(input);
        corner = {.point = point,
                  .source_uv = source_uv,
                  .source_normal = source_normal,
                  .normal = {word_float(nx), word_float(ny), word_float(nz)},
                  .source_uv_value = {word_float(source_u), word_float(source_v)},
                  .uv = {word_float(u), word_float(v)},
                  .uv1 = {word_float(u1), word_float(v1)}};
    }
    for (auto& face : result.faces) {
        auto const [first_corner, corner_count, source_face, smoothing, section] = read_words<record_words[2]>(input);
        face = {.first_corner = first_corner,
                .corner_count = corner_count,
                .source_face = source_face,
                .smoothing = smoothing,
                .section = section};
    }
    for (auto& triangle : result.triangles) {
        auto const [face, first, second, third] = read_words<record_words[3]>(input);
        triangle = {.face = face, .corners = {first, second, third}};
    }
    for (auto& section : result.sections) {
        auto const [first_triangle, triangle_count, texcoord_mask, tangent_texcoord] = read_words<record_words[4]>(input);
        section = {.first_triangle = first_triangle,
                   .triangle_count = triangle_count,
                   .texcoord_mask = texcoord_mask,
                   .tangent_texcoord = tangent_texcoord};
    }
    if (input.peek() != std::istream::traits_type::eof()) {
        throw std::runtime_error("Unexpected trailing native canonical mesh data.");
    }
    return result;
}
} // namespace tajs::assets
