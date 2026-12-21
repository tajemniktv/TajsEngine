#include "engine/assets/canonical_mesh.h"
#include "engine/assets/canonical_mesh_codec.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs::assets;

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
    constexpr std::string_view digits = "0123456789abcdef";
    std::string                result;
    for (std::size_t offset = 0; offset < hex.size(); offset += 2U) {
        result.push_back(static_cast<char>(16U * digits.find(hex[offset]) + digits.find(hex[offset + 1U])));
    }
    return result;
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
    bytes[4] = 2;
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
} // namespace
