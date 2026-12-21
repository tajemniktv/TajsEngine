#include "engine/assets/asset_database.h"
#include <sstream>
#include "tests/support/environment.h"
#include "engine/assets/mesh_pages.h"
#include "engine/assets/mesh_stream.h"
#include "engine/platform/import_scratch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <set>

namespace {
using namespace tajs::assets;

using VertexBits = std::array<unsigned, 18>;
using Face = std::array<VertexBits, 3>;

// Compare the complete oriented triangle multiset across index compaction.
std::vector<Face> faces(MeshAsset const& mesh, std::span<unsigned const> indices) {
    std::vector<Face> result;
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        Face face;
        for (unsigned j = 0; j < 3; ++j) {
            face[j] = std::bit_cast<VertexBits>(mesh.vertices.at(indices[i + j]));
        }
        result.push_back(face);
    }
    std::ranges::sort(result);
    return result;
}

void check_range(MeshAsset const& mesh, std::span<unsigned const> indices, MeshCluster const& range, unsigned& next, unsigned max_vertices,
                 unsigned max_triangles) {
    ASSERT_EQ(range.first_index, next);
    ASSERT_GT(range.index_count, 0U);
    ASSERT_EQ(range.index_count % 3, 0U);
    ASSERT_LE(range.index_count, 3 * max_triangles);
    next += range.index_count;
    ASSERT_LE(next, indices.size());
    std::set<unsigned> vertices;
    for (auto index : indices.subspan(range.first_index, range.index_count)) {
        vertices.insert(index);
        auto const& p = mesh.vertices.at(index).position;
        EXPECT_TRUE(range.min.x <= p.x && p.x <= range.max.x);
        EXPECT_TRUE(range.min.y <= p.y && p.y <= range.max.y);
        EXPECT_TRUE(range.min.z <= p.z && p.z <= range.max.z);
    }
    EXPECT_EQ(range.vertex_count, vertices.size());
    EXPECT_LE(range.vertex_count, max_vertices);
}

TEST(AssetsMeshDetail, CoincidentFanRetainsSeamsWindingAndDegenerateFaces) {
    auto source = std::make_shared<MeshAsset>();
    for (unsigned i = 0; i < 1026; ++i) {
        source->vertices.push_back({.uv = {float(i), 0}});
    }
    for (unsigned i = 1; i <= 1024; ++i) {
        source->indices.insert(source->indices.end(), {0, i, i + 1});
    }
    for (unsigned i = 0; i < 512; ++i) {
        source->indices.insert(source->indices.end(), {0, 2, 1, 0, 0, 0});
    }
    // Two extreme outliers force the skewed split path and exercise wide centroid sums.
    source->min.x = -std::numeric_limits<float>::max();
    source->max.x = std::numeric_limits<float>::max();
    source->vertices.push_back({.position = source->min});
    source->vertices.push_back({.position = source->max});
    source->indices.insert(source->indices.end(), {1026, 1026, 1026, 1027, 1027, 1027});
    auto const first = build_mesh_clusters(source);
    auto const second = build_mesh_clusters(source);
    ASSERT_EQ(first.mesh->indices.size(), source->indices.size());
    EXPECT_EQ(faces(*source, source->indices), faces(*first.mesh, first.mesh->indices));
    EXPECT_EQ(first.mesh->indices, second.mesh->indices);
    ASSERT_EQ(first.mesh->vertices.size(), second.mesh->vertices.size());
    for (std::size_t i = 0; i < first.mesh->vertices.size(); ++i) {
        EXPECT_EQ(std::bit_cast<VertexBits>(first.mesh->vertices[i]), std::bit_cast<VertexBits>(second.mesh->vertices[i]));
    }
    ASSERT_EQ(first.clusters.size(), second.clusters.size());
    unsigned next = 0;
    for (std::size_t i = 0; i < first.clusters.size(); ++i) {
        auto const& range = first.clusters[i];
        EXPECT_EQ(range.index_count, second.clusters[i].index_count);
        check_range(*first.mesh, first.mesh->indices, range, next, 64, 124);
    }
    EXPECT_EQ(next, source->indices.size());
}

TEST(AssetsMeshDetail, ParallelPartitionsPublishInSourceTreeOrder) {
    auto               source = std::make_shared<MeshAsset>();
    constexpr unsigned width = 257;
    source->max = {256, 256, 0};
    for (unsigned y = 0; y < width; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            unsigned const i = y * width + x;
            source->vertices.push_back({.position = {float(x), float(y), 0}});
            if (x && y)
                source->indices.insert(source->indices.end(), {i - width - 1, i - width, i, i, i - 1, i - width - 1});
        }
    }
    std::vector<unsigned> first, second;
    auto                  a = build_mesh_clusters(source, &first);
    auto                  b = build_mesh_clusters(source, &second);
    ASSERT_EQ(first, second);
    ASSERT_EQ(a.mesh->indices, b.mesh->indices);
    ASSERT_EQ(first.size() * 3, source->indices.size());
    std::vector<bool> seen(first.size());
    for (unsigned i = 0; i < first.size(); ++i) {
        auto face = first[i];
        ASSERT_LT(face, first.size());
        ASSERT_FALSE(seen[face]);
        seen[face] = true;
        for (unsigned j = 0; j < 3; ++j) {
            auto const& v = a.mesh->vertices.at(a.mesh->indices.at(3 * i + j));
            auto const& original = source->vertices[source->indices[3 * face + j]];
            ASSERT_EQ(std::bit_cast<VertexBits>(v), std::bit_cast<VertexBits>(original));
        }
    }
}

TEST(AssetsMeshDetail, InterleavedGridsStaySpatiallySeparateInClustersAndPages) {
    auto source = std::make_shared<MeshAsset>();
    source->max = {116, 16, 0};
    for (unsigned y = 0; y <= 16; ++y) {
        for (unsigned x = 0; x <= 16; ++x) {
            for (unsigned offset : {0U, 100U}) {
                auto const i = static_cast<unsigned>(source->vertices.size());
                source->vertices.push_back({.position = {float(x + offset), float(y), 0}});
                if (x != 0 && y != 0) {
                    source->indices.insert(source->indices.end(), {i - 36, i - 34, i, i, i - 2, i - 36});
                }
            }
        }
    }
    auto const clustered = build_mesh_clusters(source);
    auto const pages = build_mesh_pages(source);
    unsigned   next = 0;
    for (auto const& range : clustered.clusters) {
        check_range(*clustered.mesh, clustered.mesh->indices, range, next, 64, 124);
        EXPECT_LE(range.max.x - range.min.x, 16.F);
        EXPECT_LT(range.vertex_count, range.index_count);
    }
    EXPECT_EQ(next, source->indices.size());
    next = 0;
    for (auto const& page : pages.pages) {
        check_range(*pages.source, pages.fine_indices, page.bounds, next, 256, 512);
        EXPECT_LE(page.bounds.max.x - page.bounds.min.x, 16.F);
    }
    ASSERT_EQ(next, source->indices.size());
    ASSERT_EQ(next, pages.fine_indices.size());
    ASSERT_EQ(pages.source_triangles.size(), next / 3);
    std::set<unsigned> authored;
    for (unsigned i = 0; i < next; ++i) {
        auto const face = pages.source_triangles[i / 3];
        EXPECT_EQ(pages.fine_indices[i], source->indices.at(face * 3 + i % 3));
        authored.insert(face);
    }
    EXPECT_EQ(authored.size(), pages.source_triangles.size());
    EXPECT_EQ(faces(*source, source->indices), faces(*pages.source, pages.fine_indices));
}
} // namespace

TEST(AssetsMeshDetail, StreamedRemapPreservesFirstUseAndRejectsBadCounts) {
    using namespace tajs::assets;
    auto mesh = std::make_shared<MeshAsset>();
    mesh->vertices.resize(513);
    mesh->vertices[512].uv.x = 1.F;
    mesh->vertices[256].uv.y = 1.F;
    MeshPageHierarchy hierarchy;
    hierarchy.source = mesh;
    hierarchy.fine_indices = {512, 0, 256, 256, 0, 512};
    auto& page = hierarchy.pages.emplace_back();
    page.bounds.index_count = 6;
    page.bounds.vertex_count = 3;
    auto const packed = compact_mesh_page(hierarchy, 0, 0);
    EXPECT_EQ(packed->indices, (std::vector<unsigned>{0, 1, 2, 2, 1, 0}));
    ASSERT_EQ(packed->vertices.size(), 3U);
    EXPECT_EQ(packed->vertices[0].uv.x, 1.F);
    EXPECT_EQ(packed->vertices[2].uv.y, 1.F);
    for (unsigned count : {0U, 1U, 2U, 4U, 7U}) {
        page.bounds.vertex_count = count;
        EXPECT_THROW(compact_mesh_page(hierarchy, 0, 0), std::invalid_argument);
    }
    page.bounds.vertex_count = 3;
    hierarchy.fine_indices.front() = ~0U;
    EXPECT_THROW(compact_mesh_page(hierarchy, 0, 0), std::invalid_argument);
}

TEST(AssetsMeshDetail, MirroredUvsSplitDeformationAndCompressedStreamsRoundTrip) {
    using namespace tajs::assets;
    auto mesh = std::make_shared<MeshAsset>();
    mesh->texcoord_mask = 1;
    mesh->vertices = {
        {{0, 0, 0}, {0, 0, 1}, {0, 0}}, {{1, 0, 0}, {0, 0, 1}, {1, 0}}, {{0, 1, 0}, {0, 0, 1}, {0, 1}}, {{1, 1, 0}, {0, 0, 1}, {0, 0}}};
    mesh->indices = {0, 1, 2, 1, 3, 2};
    mesh->max = {1, 1, 0};
    mesh->morph_targets.resize(1);
    mesh->morph_targets[0].positions.resize(4);
    mesh->morph_targets[0].positions[1].x = 2;
    generate_tangents(*mesh);
    ASSERT_EQ(mesh->vertices.size(), 6U);
    EXPECT_EQ(mesh->vertices[1].tangent.w, -mesh->vertices[mesh->indices[3]].tangent.w);
    EXPECT_EQ(mesh->morph_targets[0].positions.at(mesh->indices[3]).x, 2);
    StaticMeshAsset asset;
    asset.primitives.push_back({.mesh = mesh});
    std::stringstream stream;
    write_static_mesh_bulk(stream, asset, true);
    auto bytes = stream.str();
    auto result = read_static_mesh_bulk(stream, bytes.size(), 4);
    ASSERT_EQ(result.size(), 1U);
    EXPECT_EQ(result.front()->indices, mesh->indices);
    EXPECT_EQ(faces(*result.front(), result.front()->indices), faces(*mesh, mesh->indices));
    std::istringstream truncated(bytes.substr(0, bytes.size() / 2));
    EXPECT_THROW(read_static_mesh_bulk(truncated, bytes.size() / 2, 4), std::runtime_error);
}

TEST(AssetsMeshDetail, StagedGeometrySurvivesReaderAndPublishesExactSectionOffsets) {
    using namespace tajs::assets;
    auto first = std::make_shared<MeshAsset>();
    auto second = std::make_shared<MeshAsset>();
    {
        GeometryStaging staging;
        first->vertices.resize(65536);
        for (unsigned i = 0; i < first->vertices.size(); ++i) {
            auto& v = first->vertices[i];
            v.position = {float(i), float(i % 7), 0};
            v.normal = {0, 0, 1};
            v.tangent = {1, 0, 0, 1};
        }
        first->max = {65535, 6, 0};
        first->indices = {0, 1, 7};
        *second = *first;
        second->vertices.resize(8);
        second->max = {7, 6, 0};
        staging.stage(*first);
        staging.stage(*second);
        ASSERT_TRUE(first->vertices.get_allocator().storage);
        EXPECT_EQ(first->vertices.get_allocator().storage, second->indices.get_allocator().storage);
    }
    auto editable = *second;
    EXPECT_FALSE(editable.vertices.get_allocator().storage);
    editable.vertices.front().position.x = 3;
    EXPECT_EQ(second->vertices.front().position.x, 0);
    StaticMeshAsset asset;
    asset.primitives.push_back({.mesh = first});
    asset.primitives.push_back({.mesh = second});
    std::ostringstream expected(std::ios::binary);
    auto const         offsets = write_indexed_geometry(expected, asset, false);
    bool               published = false;
    tajs::platform::spool_import_product(
        [&](std::ostream& out) { EXPECT_EQ(write_indexed_geometry(out, asset, false), offsets); },
        [&](std::span<std::uint8_t const> bytes) {
            published = true;
            EXPECT_EQ(bytes.size(), offsets.back());
            EXPECT_TRUE((std::string_view(reinterpret_cast<char const*>(bytes.data()), bytes.size()) == expected.view()));
        });
    EXPECT_TRUE(published);
    EXPECT_THROW(tajs::platform::spool_import_product([](std::ostream&) { throw std::runtime_error("cancelled"); }, [](auto) { FAIL(); }),
                 std::runtime_error);
}

TEST(AssetsMeshDetail, StagedGeometryReleasesMappingAfterLastStreamRetires) {
    using namespace tajs::assets;
    GeometryStaging                          staging;
    std::weak_ptr<std::pmr::memory_resource> backing;
    {
        MeshAsset survivor;
        survivor.vertices = {{.position = {3, 5, 7}}};
        survivor.indices = {0};
        survivor.topology = MeshTopology::Points;
        {
            MeshAsset large;
            large.vertices.resize(65536);
            large.indices = {0, 1, 2};
            staging.stage(large);
            backing = large.vertices.get_allocator().storage;
            ASSERT_FALSE(backing.expired());
            staging.stage(survivor);
            ASSERT_EQ(survivor.vertices.get_allocator().storage, backing.lock());
        }
        ASSERT_FALSE(backing.expired());
        EXPECT_EQ(survivor.vertices.front().position.z, 7.F);
        EXPECT_EQ(survivor.indices.front(), 0U);
    }
    EXPECT_TRUE(backing.expired());
}

TEST(AssetsMeshDetail, StagedGeometryChargesSharedMappingOnceAndKeepsFullExtentForTinySlice) {
    using namespace tajs::assets;
    constexpr std::size_t block_bytes = 8U << 20;
    auto                  large = std::make_shared<MeshAsset>();
    auto                  tiny = std::make_shared<MeshAsset>();
    auto                  other = std::make_shared<MeshAsset>();
    large->vertices.resize(65536);
    large->indices = {0, 1, 2};
    tiny->vertices = {{.position = {3, 5, 7}}};
    tiny->indices = {0};
    tiny->topology = MeshTopology::Points;
    other->vertices.resize(65536);
    other->indices = {0, 1, 2};
    {
        GeometryStaging staging;
        staging.stage(*large);
        staging.stage(*tiny);
        staging.stage(*other);
    }
    std::array<std::shared_ptr<MeshAsset const>, 3> batch{large, tiny, other};
    EXPECT_EQ(staged_geometry_backing_bytes(batch), 2 * block_bytes);
    large.reset();
    other.reset();
    batch = {tiny, nullptr, nullptr};
    EXPECT_EQ(staged_geometry_backing_bytes(batch), block_bytes);
    batch = {std::make_shared<MeshAsset>(*tiny), nullptr, nullptr};
    EXPECT_EQ(staged_geometry_backing_bytes(batch), 0U);
}
