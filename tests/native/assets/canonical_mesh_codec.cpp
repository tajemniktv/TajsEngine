#include "engine/assets/canonical_mesh.h"
#include "engine/assets/canonical_mesh_codec.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs::assets;

std::string decode_hex(std::string_view hex) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string                result;
    for (std::size_t offset = 0; offset < hex.size(); offset += 2U) {
        result.push_back(static_cast<char>(16U * digits.find(hex[offset]) + digits.find(hex[offset + 1U])));
    }
    return result;
}

std::string canonical_bytes() {
    // One triangle, with native winding {0, 2, 1} and source winding {0, 1, 2}.
    constexpr std::string_view hex = "544a434d01000000"                         // magic and version
                                     "0300000003000000010000000100000001000000" // counts
                                     "00000000000000000000000029000000"         // points
                                     "0000803f000000000000000007000000"
                                     "000000000000803f0000000020000000"
                                     "0000000004000000080000000000000000000000000080bf" // corner 0 and normal
                                     "0000803e0000003f0000003f0000803e0000803f00000040" // source UV, UV and UV1
                                     "0100000000000000ffffffff0000000000000000000080bf" // explicitly authored zero UV
                                     "000000000000000000000000000000000000000000000000"
                                     "02000000ffffffffffffffff0000000000000000000080bf" // missing UV and normal
                                     "000000000000000000000000000000000000000000000000"
                                     "0000000003000000170000000200000000000000" // face with smoothing group 2
                                     "00000000000000000200000001000000"         // triangle and source corner map
                                     "00000000010000000300000001000000";        // section with tangent UV1
    return decode_hex(hex);
}

std::string indexed_bytes() {
    return decode_hex("544a434d020000000100000003000000" // TJCM v2, one section, raw native geometry v3
                      "05000000"                         // authored normal and color
                      "01000000010000004707000000010301" // one section, name G, source ordinal 7, UV1 tangents
                      "000000000000000000000000"         // min (0,0,0)
                      "0000803f0000803f00000000"         // max (1,1,0)
                      "03000000"                         // three vertices of 18 floats
                      "0000008000000000000000000000000000000000000080bf0000000000000000"
                      "000000000000000000000000000000000000003f0000803f0000803e0000003f0000403f0000803f"
                      "0000803f00000000000000000000000000000000000080bf0000803f00000000"
                      "000000000000000000000000000000000000803f000000000000803f0000803f0000803f0000803f"
                      "000000000000803f000000000000000000000000000080bf000000000000803f"
                      "00000000000000000000000000000000000000000000803f0000803f0000803f0000803f0000803f"
                      "03000000010000000200000000000000" // source triangle order {1, 2, 0}
                      "000000000000000000000000000200"); // no deformation, triangle topology, surface shading
}

CanonicalMesh read(std::string const& bytes, std::uint64_t declared_size) {
    std::istringstream input(bytes, std::ios::binary);
    return read_canonical_mesh_bulk(input, declared_size);
}

TEST(AssetsCanonicalMeshCodec, ReadsIndependentLittleEndianFixture) {
    auto const bytes = canonical_bytes();
    ASSERT_EQ(bytes.size(), 272U);
    auto const mesh = read(bytes, bytes.size());
    ASSERT_EQ(mesh.points.size(), 3U);
    ASSERT_EQ(mesh.corners.size(), 3U);
    ASSERT_EQ(mesh.faces.size(), 1U);
    ASSERT_EQ(mesh.triangles.size(), 1U);
    ASSERT_EQ(mesh.sections.size(), 1U);
    EXPECT_EQ(mesh.points[0].source_point, 41U);
    EXPECT_EQ(mesh.points[1].position.x, 1.F);
    EXPECT_EQ(mesh.points[2].position.y, 1.F);
    EXPECT_EQ(mesh.corners[0].source_uv, 4U);
    EXPECT_EQ(mesh.corners[0].source_normal, 8U);
    EXPECT_EQ(mesh.corners[0].normal.z, -1.F);
    EXPECT_EQ(mesh.corners[0].source_uv_value.x, 0.25F);
    EXPECT_EQ(mesh.corners[0].uv.x, 0.5F);
    EXPECT_EQ(mesh.corners[0].uv1.y, 2.F);
    EXPECT_EQ(mesh.corners[1].source_uv, 0U);
    EXPECT_EQ(mesh.corners[1].source_uv_value.x, 0.F);
    EXPECT_EQ(mesh.corners[2].source_uv, missing_mesh_attribute);
    EXPECT_EQ(mesh.corners[2].source_normal, missing_mesh_attribute);
    EXPECT_EQ(mesh.faces[0].corner_count, 3U);
    EXPECT_EQ(mesh.faces[0].source_face, 23U);
    EXPECT_EQ(mesh.faces[0].smoothing, 2U);
    EXPECT_EQ(mesh.triangles[0].corners, (std::array{0U, 2U, 1U}));
    EXPECT_EQ(mesh.sections[0].texcoord_mask, 3U);
    EXPECT_EQ(mesh.sections[0].tangent_texcoord, 1U);
    EXPECT_EQ(canonical_mesh_bulk_size(mesh), bytes.size());
    std::ostringstream output(std::ios::binary);
    write_canonical_mesh_bulk(output, mesh);
    EXPECT_EQ(output.str(), bytes);
}

TEST(AssetsCanonicalMeshCodec, RejectsUnsupportedFormatAndCounts) {
    auto bytes = canonical_bytes();
    bytes[0] = 'X';
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);

    bytes = canonical_bytes();
    bytes[4] = 3;
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);

    bytes = canonical_bytes();
    bytes[8] = 4;
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);

    bytes.replace(8U, 4U, 4U, static_cast<char>(0xff));
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);
}

TEST(AssetsCanonicalMeshCodec, RejectsShortAndExtendedObjects) {
    auto const bytes = canonical_bytes();
    auto const truncated = bytes.substr(0, bytes.size() - 1U);
    EXPECT_THROW(read(bytes.substr(0, 6U), 6U), std::runtime_error);
    EXPECT_THROW(read(truncated, truncated.size()), std::runtime_error);
    EXPECT_THROW(read(truncated, bytes.size()), std::runtime_error);
    EXPECT_THROW(read(bytes + 'X', bytes.size() + 1U), std::runtime_error);
    EXPECT_THROW(read(bytes + 'X', bytes.size()), std::runtime_error);
    EXPECT_THROW(read(bytes, std::uint64_t{UINT32_MAX} + 1U), std::runtime_error);
}

TEST(AssetsCanonicalMeshCodec, ReadsIndependentIndexedFixture) {
    auto const bytes = indexed_bytes();
    auto const mesh = read(bytes, bytes.size());
    ASSERT_EQ(mesh.indexed.size(), 1U);
    EXPECT_TRUE(mesh.points.empty());
    EXPECT_TRUE(mesh.corners.empty());
    EXPECT_TRUE(mesh.faces.empty());
    EXPECT_TRUE(mesh.triangles.empty());
    EXPECT_TRUE(mesh.sections.empty());
    auto const& section = mesh.indexed[0];
    EXPECT_TRUE(section.has_normals);
    EXPECT_FALSE(section.has_tangents);
    EXPECT_TRUE(section.has_colors);
    ASSERT_TRUE(section.source);
    auto const& source = *section.source;
    EXPECT_EQ(source.source_mesh_name, "G");
    EXPECT_EQ(source.source_primitive_index, 7U);
    EXPECT_TRUE(source.source_name_unique);
    EXPECT_EQ(source.tangent_texcoord, 1U);
    EXPECT_EQ(source.texcoord_mask, 3U);
    EXPECT_EQ(source.indices, (MeshStream<std::uint32_t>{1U, 2U, 0U}));
    ASSERT_EQ(source.vertices.size(), 3U);
    EXPECT_EQ(std::bit_cast<std::uint32_t>(source.vertices[0].position.x), 0x80000000U);
    EXPECT_EQ(source.vertices[0].normal.z, -1.F);
    EXPECT_EQ(source.vertices[0].uv1.x, 0.5F);
    EXPECT_EQ(source.vertices[0].color.z, 0.75F);
    EXPECT_EQ(source.vertices[1].position.x, 1.F);
    EXPECT_EQ(source.vertices[2].position.y, 1.F);
    EXPECT_EQ(canonical_mesh_bulk_size(mesh), bytes.size());
    std::ostringstream output(std::ios::binary);
    write_canonical_mesh_bulk(output, mesh);
    EXPECT_EQ(output.str(), bytes);
}

TEST(AssetsCanonicalMeshCodec, UsesRecordedWindingForNativeAndReflectedSections) {
    auto bytes = indexed_bytes();
    // Same three points and same boundary. Only the boundary-to-draw
    // permutation differs. An already native section must stay in order.
    auto const native = read(bytes, bytes.size());
    EXPECT_EQ(canonical_triangle(native, 0, 0).corners, (std::array{0U, 1U, 2U}));
    EXPECT_EQ(build_mesh_section(native, 0).indices, (MeshStream<std::uint32_t>{1U, 2U, 0U}));
    bytes[16] |= 8;
    auto const reflected = read(bytes, bytes.size());
    EXPECT_EQ(canonical_triangle(reflected, 0, 0).corners, (std::array{0U, 2U, 1U}));
    EXPECT_EQ(build_mesh_section(reflected, 0).indices, (MeshStream<std::uint32_t>{1U, 0U, 2U}));
}

TEST(AssetsCanonicalMeshCodec, RejectsInvalidIndexedPayload) {
    auto bytes = indexed_bytes();
    bytes[16] = 16;
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);

    bytes = indexed_bytes();
    bytes[8] = 2;
    bytes.insert(20U, 4U, '\0'); // claim a second flag record for one source section
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);
    bytes.replace(8U, 4U, 4U, static_cast<char>(0xff));
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);

    bytes = indexed_bytes();
    bytes[12] = 4;
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);

    bytes = indexed_bytes();
    bytes[bytes.size() - 19U] = 3; // last index references one past the final vertex
    EXPECT_THROW(read(bytes, bytes.size()), std::runtime_error);

    bytes = indexed_bytes();
    EXPECT_THROW(read(bytes.substr(0U, bytes.size() - 1U), bytes.size()), std::runtime_error);
    EXPECT_THROW(read(bytes + 'X', bytes.size()), std::runtime_error);
    EXPECT_THROW(read(bytes + 'X', bytes.size() + 1U), std::runtime_error);
}

TEST(AssetsCanonicalMeshCodec, CompressesSharedVerticesWithoutReordering) {
    auto source = std::make_shared<MeshAsset>();
    // Cross the fixed 64 KiB vertex chunk boundary with shared source vertices.
    source->vertices.resize(1024U, MeshVertex{.normal = {0.F, 0.F, 1.F}, .tangent = {1.F, 0.F, 0.F, 1.F}});
    source->vertices[0U].position.x = 1.F;
    source->vertices[901U].position.x = -0.F;
    source->vertices[902U].position.y = 1.F;
    source->vertices[1023U].position = {1.F, 1.F, 0.F};
    source->max = {1.F, 1.F, 0.F};
    source->vertices[902U].uv1 = {0.75F, 0.25F};
    source->vertices[902U].tangent.w = -1.F;
    source->indices = {901U, 0U, 902U, 902U, 1023U, 901U};
    source->texcoord_mask = 2U;
    source->tangent_texcoord = 1U;
    auto points = std::make_shared<MeshAsset>();
    points->topology = MeshTopology::Points;
    points->shading = MeshShading::Unlit;
    points->source_primitive_index = 4U;
    points->vertices.resize(2U);
    points->indices = {1U, 0U};
    points->skin_vertices = {{0U, 1U}, {1U, 1U}};
    points->skin_influences = {{5U, 1.F}, {3U, 1.F}};
    points->morph_targets = {{.name = "Lift", .positions = {{0.F, 0.F, 0.F}, {0.F, 0.F, 0.5F}}, .normals = {}, .tangents = {}}};
    CanonicalMesh mesh;
    mesh.indexed = {{.source = source, .has_normals = true, .has_tangents = true}, {.source = points}};

    std::ostringstream output(std::ios::binary);
    write_canonical_mesh_bulk(output, mesh);
    auto const bytes = output.str();
    EXPECT_LT(bytes.size(), 4096U);
    EXPECT_GE(canonical_mesh_bulk_size(mesh), bytes.size());
    auto const restored = read(bytes, bytes.size());
    ASSERT_EQ(restored.indexed.size(), 2U);
    EXPECT_TRUE(restored.indexed[0].has_tangents);
    EXPECT_TRUE(restored.indexed[0].has_normals);
    EXPECT_FALSE(restored.indexed[0].has_colors);
    ASSERT_TRUE(restored.indexed[0].source);
    auto const& decoded = *restored.indexed[0].source;
    EXPECT_EQ(decoded.indices, source->indices);
    ASSERT_EQ(decoded.vertices.size(), 1024U);
    EXPECT_EQ(std::bit_cast<std::uint32_t>(decoded.vertices[901U].position.x), 0x80000000U);
    EXPECT_EQ(decoded.vertices[902U].uv1.x, 0.75F);
    EXPECT_EQ(decoded.vertices[902U].tangent.w, -1.F);
    ASSERT_TRUE(restored.indexed[1].source);
    auto const& decoded_points = *restored.indexed[1].source;
    EXPECT_EQ(decoded_points.topology, MeshTopology::Points);
    EXPECT_EQ(decoded_points.shading, MeshShading::Unlit);
    EXPECT_EQ(decoded_points.source_primitive_index, 4U);
    EXPECT_EQ(decoded_points.indices, (MeshStream<std::uint32_t>{1U, 0U}));
    ASSERT_EQ(decoded_points.skin_vertices.size(), 2U);
    ASSERT_EQ(decoded_points.skin_influences.size(), 2U);
    EXPECT_EQ(decoded_points.skin_vertices[1U].first, 1U);
    EXPECT_EQ(decoded_points.skin_influences[1U].joint, 3U);
    ASSERT_EQ(decoded_points.morph_targets.size(), 1U);
    EXPECT_EQ(decoded_points.morph_targets[0U].name, "Lift");
    ASSERT_EQ(decoded_points.morph_targets[0U].positions.size(), 2U);
    EXPECT_EQ(decoded_points.morph_targets[0U].positions[1U].z, 0.5F);
}
} // namespace
