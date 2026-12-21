#include "engine/assets/canonical_mesh_codec.h"

#include "engine/assets/canonical_mesh.h"
#include "engine/assets/mesh_stream.h"

#include <array>
#include <bit>
#include <cstddef>
#include <istream>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tajs::assets {
namespace {
static_assert(std::endian::native == std::endian::little && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559);

constexpr std::uint32_t magic = 0x4d434a54U; // TJCM
constexpr std::uint32_t polygon_version = 1U;
constexpr std::uint32_t indexed_version = 2U;
// Each record is composed of 32-bit little-endian words. Fields are listed
// explicitly below so no C++ struct layout or padding enters the format.
constexpr std::array record_words{4U, 12U, 5U, 4U, 4U};
using RecordCounts = std::array<std::uint32_t, record_words.size()>;
constexpr auto          header_size = (2U + record_words.size()) * sizeof(std::uint32_t);
constexpr auto          indexed_header_size = 4U * sizeof(std::uint32_t);
constexpr auto          geometry_count_size = sizeof(std::uint32_t);
constexpr auto          attribute_flags_size = sizeof(std::uint32_t);
constexpr std::uint32_t normal_flag = 1U, tangent_flag = 2U, color_flag = 4U, reverse_winding_flag = 8U;
constexpr std::uint32_t fallback_flag = 32U, accumulated_flag = 64U, boundaries_flag = 128U;
constexpr std::uint32_t geometry_raw_version = 3U, geometry_chunked_version = 5U;
// Name length, source ordinal, three attribute bytes, bounds, five stream
// counts, deform-normal flag, topology and shading from static mesh bulk.
constexpr std::uint64_t geometry_record_size = 4U + 4U + 3U + 24U + 5U * 4U + 1U + 2U;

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

void add_payload_bytes(std::uint64_t& size, std::uint64_t bytes) {
    if (bytes > UINT32_MAX - size) {
        throw std::length_error("A native canonical mesh payload is too large.");
    }
    size += bytes;
}

std::uint64_t boundary_size(std::size_t corners, std::size_t faces, std::size_t triangles) {
    return 16ULL + 4ULL * checked_count(corners) + 20ULL * checked_count(faces) + 16ULL * checked_count(triangles);
}

std::uint64_t indexed_bulk_size(CanonicalMesh const& mesh) {
    if (!mesh.points.empty() || !mesh.corners.empty() || !mesh.faces.empty() || !mesh.triangles.empty() || !mesh.sections.empty()) {
        throw std::invalid_argument("A canonical mesh cannot combine indexed and polygon sections.");
    }
    std::uint64_t size = indexed_header_size + geometry_count_size;
    auto const&   boundary = mesh.boundaries;
    if (boundary.point_count) {
        add_payload_bytes(size, boundary_size(boundary.corner_points.size(), boundary.faces.size(), boundary.triangles.size()));
    }
    add_payload_bytes(size, attribute_flags_size * std::uint64_t{checked_count(mesh.indexed.size())});
    for (auto const& section : mesh.indexed) {
        if (!section.source) {
            throw std::invalid_argument("A canonical indexed section is missing its source geometry.");
        }
        auto const& source = *section.source;
        add_payload_bytes(size, geometry_record_size + checked_count(source.source_mesh_name.size()) +
                                    72ULL * checked_count(source.vertices.size()) + 4ULL * checked_count(source.indices.size()) +
                                    8ULL * checked_count(source.skin_vertices.size()) +
                                    8ULL * checked_count(source.skin_influences.size()));
        for (auto const& target : source.morph_targets) {
            add_payload_bytes(size, 16ULL + checked_count(target.name.size()) + 12ULL * checked_count(target.positions.size()) +
                                        12ULL * checked_count(target.normals.size()) + 12ULL * checked_count(target.tangents.size()));
        }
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

void require_end(std::istream& input) {
    if (input.peek() != std::istream::traits_type::eof()) {
        throw std::runtime_error("Unexpected trailing native canonical mesh data.");
    }
}

void write_indexed_bulk(std::ostream& output, CanonicalMesh const& mesh) {
    StaticMeshAsset geometry;
    geometry.primitives.reserve(mesh.indexed.size());
    bool compressed = false;
    for (auto const& section : mesh.indexed) {
        geometry.primitives.push_back({.mesh = section.source});
        compressed |= section.source->vertices.size() >= 256U;
    }
    auto const start = compressed ? output.tellp() : std::ostream::pos_type{};
    if (start == std::ostream::pos_type(-1)) {
        throw std::runtime_error("Could not determine the canonical mesh output offset.");
    }
    write_words(output, std::array{magic, indexed_version, checked_count(mesh.indexed.size()),
                                   compressed ? geometry_chunked_version : geometry_raw_version});
    for (auto const& section : mesh.indexed) {
        auto const flags = (section.has_normals ? normal_flag : 0U) | (section.has_tangents ? tangent_flag : 0U) |
                           (section.has_colors ? color_flag : 0U) | (section.reverse_winding ? reverse_winding_flag : 0U) |
                           (section.frames == FrameGeneration::MikkWithFallback ? fallback_flag : 0U) |
                           (section.frames == FrameGeneration::Accumulated ? accumulated_flag : 0U) |
                           (mesh.boundaries.point_count && &section == &mesh.indexed.front() ? boundaries_flag : 0U);
        write_words(output, std::array{flags});
    }
    auto const& boundary = mesh.boundaries;
    if (boundary.point_count) {
        write_words(output, std::array{boundary.point_count, checked_count(boundary.corner_points.size()),
                                       checked_count(boundary.faces.size()), checked_count(boundary.triangles.size())});
        if (!output.write(reinterpret_cast<char const*>(boundary.corner_points.data()),
                          static_cast<std::streamsize>(boundary.corner_points.size() * 4ULL))) {
            throw std::runtime_error("Could not write native boundary points.");
        }
        for (auto const& face : boundary.faces) {
            write_words(output, std::array{face.first_corner, face.corner_count, face.source_face, face.smoothing, face.section});
        }
        for (auto const& tri : boundary.triangles) {
            write_words(output, std::array{tri.face, tri.corners[0], tri.corners[1], tri.corners[2]});
        }
    }
    if (compressed) {
        auto const offsets = write_indexed_geometry(output, geometry, true);
        if (offsets.back() - static_cast<std::uint64_t>(start) > UINT32_MAX) {
            throw std::length_error("A native canonical mesh payload is too large.");
        }
    } else {
        write_static_mesh_bulk(output, geometry);
    }
}

CanonicalMesh read_indexed_bulk(std::istream& input, std::uint64_t size) {
    if (size < indexed_header_size + geometry_count_size) {
        throw std::runtime_error("Invalid canonical indexed mesh payload size.");
    }
    auto const [count, geometry_version] = read_words<2U>(input);
    auto const remaining = size - indexed_header_size;
    if (!count || count > (remaining - geometry_count_size) / (attribute_flags_size + geometry_record_size) ||
        (geometry_version != geometry_raw_version && geometry_version != geometry_chunked_version)) {
        throw std::runtime_error("Invalid canonical indexed mesh section count or geometry version.");
    }
    CanonicalMesh result;
    result.indexed.resize(count);
    bool has_boundaries = false;
    for (auto& section : result.indexed) {
        auto const [flags] = read_words<1U>(input);
        if ((flags &
             ~(normal_flag | tangent_flag | color_flag | reverse_winding_flag | accumulated_flag | fallback_flag | boundaries_flag)) ||
            ((flags & accumulated_flag) && (flags & fallback_flag)) || ((flags & boundaries_flag) && &section != &result.indexed.front())) {
            throw std::runtime_error("Invalid canonical indexed mesh attribute flags.");
        }
        has_boundaries |= (flags & boundaries_flag) != 0;
        section.frames = flags & accumulated_flag ? FrameGeneration::Accumulated
                         : flags & fallback_flag  ? FrameGeneration::MikkWithFallback
                                                  : FrameGeneration::Mikk;
        section.has_normals = (flags & normal_flag) != 0U;
        section.has_tangents = (flags & tangent_flag) != 0U;
        section.has_colors = (flags & color_flag) != 0U;
        section.reverse_winding = (flags & reverse_winding_flag) != 0U;
    }
    auto geometry_size = remaining - attribute_flags_size * std::uint64_t{count};
    if (has_boundaries) {
        auto const [points, corners, faces, triangles] = read_words<4>(input);
        auto const bytes = boundary_size(corners, faces, triangles);
        if (!points || !faces || !triangles || faces * 3ULL > corners ||
            bytes + geometry_count_size + geometry_record_size * count > geometry_size) {
            throw std::runtime_error("Invalid indexed boundary counts.");
        }
        geometry_size -= bytes;
        auto& boundary = result.boundaries;
        boundary.point_count = points;
        boundary.corner_points.resize(corners);
        if (!input.read(reinterpret_cast<char*>(boundary.corner_points.data()), static_cast<std::streamsize>(corners * 4ULL))) {
            throw std::runtime_error("Truncated native boundary points.");
        }
        boundary.faces.resize(faces);
        for (auto& face : boundary.faces) {
            auto const [first, n, index, smoothing, section] = read_words<5>(input);
            face = {first, n, index, smoothing, section};
        }
        boundary.triangles.resize(triangles);
        for (auto& tri : boundary.triangles) {
            auto const [face, a, b, c] = read_words<4>(input);
            tri = {face, {a, b, c}};
        }
    }
    try {
        auto sections = read_static_mesh_bulk(input, geometry_size, geometry_version);
        if (sections.size() != count) {
            throw std::runtime_error("Canonical indexed mesh geometry and attribute counts disagree.");
        }
        for (std::size_t i = 0; i < sections.size(); ++i) {
            result.indexed[i].source = std::move(sections[i]);
        }
    } catch (std::invalid_argument const& error) {
        throw std::runtime_error(error.what());
    }
    require_end(input);
    return result;
}
} // namespace

std::uint64_t canonical_mesh_bulk_size(CanonicalMesh const& mesh) {
    if (!mesh.indexed.empty()) {
        return indexed_bulk_size(mesh);
    }
    auto const size = bulk_size(record_counts(mesh));
    if (size > UINT32_MAX) {
        throw std::length_error("A native canonical mesh payload is too large.");
    }
    return size;
}

void write_canonical_mesh_bulk(std::ostream& output, CanonicalMesh const& mesh) {
    static_cast<void>(canonical_mesh_bulk_size(mesh));
    if (!mesh.indexed.empty()) {
        write_indexed_bulk(output, mesh);
        return;
    }
    write_words(output, std::array{magic, polygon_version});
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
    if (size < 2U * sizeof(std::uint32_t) || size > UINT32_MAX) {
        throw std::runtime_error("Invalid native canonical mesh payload size.");
    }
    auto const [tag, stored_version] = read_words<2U>(input);
    if (tag == magic && stored_version == indexed_version) {
        return read_indexed_bulk(input, size);
    }
    if (tag != magic || stored_version != polygon_version) {
        throw std::runtime_error("Unsupported native canonical mesh bulk format.");
    }
    if (size < header_size) {
        throw std::runtime_error("Invalid native canonical mesh payload size.");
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
                         .sections = std::vector<CanonicalSection>(section_total),
                         .indexed = {}};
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
    require_end(input);
    return result;
}
} // namespace tajs::assets
