#include "tests/support/environment.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/terrain.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace tajs::assets;

using tajs::test::require;

template <class Function> void rejects(Function const& function, char const* message) {
    bool rejected = false;
    try {
        function();
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, message);
}

TerrainSource fixture(unsigned columns, unsigned rows) {
    TerrainSource source{
        .columns = columns, .rows = rows, .width_m = 17.3F, .depth_m = 11.7F, .height_scale_m = 3.2F, .uv_tile_m = 2.5F, .chunk_cells = 8U};
    source.heights.reserve(static_cast<std::size_t>(columns) * rows);
    for (unsigned z = 0U; z < rows; ++z) {
        for (unsigned x = 0U; x < columns; ++x) {
            source.heights.push_back(.3F * std::sin(static_cast<float>(x) * .83F) + .2F * std::cos(static_cast<float>(z) * .71F) +
                                     .013F * static_cast<float>(x * z));
        }
    }
    return source;
}

double cross(double ax, double az, double bx, double bz) { return ax * bz - az * bx; }

double mesh_height(MeshAsset const& mesh, double x, double z) {
    for (std::size_t index = 0U; index < mesh.indices.size(); index += 3U) {
        auto const&  a = mesh.vertices[mesh.indices[index]].position;
        auto const&  b = mesh.vertices[mesh.indices[index + 1U]].position;
        auto const&  c = mesh.vertices[mesh.indices[index + 2U]].position;
        double const area = cross(static_cast<double>(b.x) - a.x, static_cast<double>(b.z) - a.z, static_cast<double>(c.x) - a.x,
                                  static_cast<double>(c.z) - a.z);
        double const u = cross(x - a.x, z - a.z, static_cast<double>(c.x) - a.x, static_cast<double>(c.z) - a.z) / area;
        double const v = cross(static_cast<double>(b.x) - a.x, static_cast<double>(b.z) - a.z, x - a.x, z - a.z) / area;
        if (u >= -1e-8 && v >= -1e-8 && u + v <= 1.0 + 1e-8) {
            return a.y + u * (static_cast<double>(b.y) - a.y) + v * (static_cast<double>(c.y) - a.y);
        }
    }
    throw std::runtime_error("Every interior terrain point must lie in a published triangle.");
}

using Segment = std::array<float, 6U>;

std::vector<Segment> boundary(MeshAsset const& mesh, unsigned axis, float coordinate) {
    std::vector<Segment> result;
    auto                 component = [axis](DirectX::XMFLOAT3 const& p) { return axis == 0U ? p.x : p.z; };
    for (std::size_t index = 0U; index < mesh.indices.size(); index += 3U) {
        for (unsigned edge = 0U; edge < 3U; ++edge) {
            auto const& a = mesh.vertices[mesh.indices[index + edge]].position;
            auto const& b = mesh.vertices[mesh.indices[index + (edge + 1U) % 3U]].position;
            if (component(a) == coordinate && component(b) == coordinate) {
                std::array from{a.x, a.y, a.z}, to{b.x, b.y, b.z};
                if (to < from) {
                    std::swap(from, to);
                }
                result.push_back({from[0], from[1], from[2], to[0], to[1], to[2]});
            }
        }
    }
    std::ranges::sort(result);
    return result;
}

void geometry_and_cracks(unsigned columns, unsigned rows) {
    auto const  source = fixture(columns, rows);
    auto const  chunks = build_terrain_chunks(source);
    std::size_t triangles = 0;
    for (auto const& chunk : chunks) {
        auto const& fine = *chunk->levels.front().mesh;
        triangles += fine.indices.size() / 3U;
        for (auto const& level : chunk->levels) {
            auto const& mesh = *level.mesh;
            for (auto const& vertex : mesh.vertices) {
                require(vertex.position.x >= fine.min.x && vertex.position.x <= fine.max.x && vertex.position.z >= fine.min.z &&
                            vertex.position.z <= fine.max.z && vertex.position.y >= fine.min.y - 1e-6F &&
                            vertex.position.y <= fine.max.y + 1e-6F,
                        "Every selected LOD must stay inside the full-resolution culling bounds.");
                double const length = std::hypot(vertex.normal.x, vertex.normal.y, vertex.normal.z);
                require(std::abs(length - 1.0) < 1e-6 && vertex.normal.y > 0 && vertex.tangent.w == -1.0F,
                        "Terrain normals and handed tangents must remain finite, normalized and upward.");
                if (vertex.position.x == fine.min.x || vertex.position.x == fine.max.x || vertex.position.z == fine.min.z ||
                    vertex.position.z == fine.max.z) {
                    require(
                        std::ranges::any_of(fine.vertices,
                                            [&](auto const& original) { return std::memcmp(&vertex, &original, sizeof(MeshVertex)) == 0; }),
                        "LOD boundary attributes must be bit-identical to the authored fine samples.");
                }
            }
            double area = 0;
            for (std::size_t index = 0U; index < mesh.indices.size(); index += 3U) {
                auto const&  a = mesh.vertices.at(mesh.indices[index]).position;
                auto const&  b = mesh.vertices.at(mesh.indices[index + 1U]).position;
                auto const&  c = mesh.vertices.at(mesh.indices[index + 2U]).position;
                double const signed_area = cross(static_cast<double>(b.x) - a.x, static_cast<double>(b.z) - a.z,
                                                 static_cast<double>(c.x) - a.x, static_cast<double>(c.z) - a.z);
                require(signed_area < 0, "Every terrain triangle must have nondegenerate upward winding, including partial chunks.");
                area -= signed_area * .5;
            }
            double const expected = (static_cast<double>(fine.max.x) - fine.min.x) * (static_cast<double>(fine.max.z) - fine.min.z);
            require(std::abs(area - expected) < expected * 1e-8,
                    "The selected triangles must cover the complete chunk with no missing or repeated area.");
            for (unsigned axis : {0U, 2U}) {
                for (float coordinate : {axis == 0U ? fine.min.x : fine.min.z, axis == 0U ? fine.max.x : fine.max.z}) {
                    require(boundary(mesh, axis, coordinate) == boundary(fine, axis, coordinate),
                            "All detail levels must retain the complete fine boundary segment sequence without skirts.");
                }
            }
            for (unsigned z = 0U; z < 23U; ++z) {
                for (unsigned x = 0U; x < 29U; ++x) {
                    double const px = std::lerp(static_cast<double>(fine.min.x), static_cast<double>(fine.max.x), (x + .37) / 29.0);
                    double const pz = std::lerp(static_cast<double>(fine.min.z), static_cast<double>(fine.max.z), (z + .61) / 23.0);
                    double const difference = std::abs(mesh_height(mesh, px, pz) - mesh_height(fine, px, pz));
                    require(difference <= level.maximum_error_m + 2e-6,
                            "The published local-metre error bound must cover triangle-interior and crossed-edge height differences.");
                }
            }
        }
    }
    require(triangles == static_cast<std::size_t>(columns - 1U) * (rows - 1U) * 2U,
            "Chunking must preserve every authored fine triangle, including arbitrary non-power-of-two dimensions.");
    for (auto const& a : chunks) {
        for (auto const& b : chunks) {
            bool const horizontal = a->first_column + a->cell_columns == b->first_column && a->first_row == b->first_row;
            bool const vertical = a->first_row + a->cell_rows == b->first_row && a->first_column == b->first_column;
            if (!horizontal && !vertical) {
                continue;
            }
            unsigned const axis = horizontal ? 0U : 2U;
            float const    coordinate = horizontal ? a->levels.front().mesh->max.x : a->levels.front().mesh->max.z;
            for (auto const& left : a->levels) {
                for (auto const& right : b->levels) {
                    require(boundary(*left.mesh, axis, coordinate) == boundary(*right.mesh, axis, coordinate),
                            "Independent adjacent LOD choices must share exactly the same geometric edge segments.");
                }
            }
        }
    }
}

void affine_planes_and_reuse() {
    auto source = fixture(33U, 25U);
    source.width_m = 32;
    source.depth_m = 24;
    source.height_scale_m = 2;
    for (unsigned z = 0U; z < source.rows; ++z) {
        for (unsigned x = 0U; x < source.columns; ++x) {
            source.heights[static_cast<std::size_t>(z) * source.columns + x] = .25F * x - .125F * z + 1;
        }
    }
    auto const original = build_terrain_chunks(source);
    require(original.size() == 12U && original.front()->levels.size() > 1U, "The plane fixture must exercise multiple chunks and LODs.");
    for (auto const& chunk : original) {
        for (auto const& level : chunk->levels) {
            require(level.maximum_error_m == 0, "Exactly affine metre-scale terrain must coarsen with zero height error.");
        }
    }
    auto changed = source;
    changed.heights[3U * source.columns + 3U] += 1;
    auto const local = build_terrain_chunks(changed, &source, original);
    for (std::size_t index = 0U; index < original.size(); ++index) {
        require((local[index] != original[index]) == (index == 0U),
                "An interior edit must regenerate only its affected immutable chunk products.");
    }
    changed = source;
    changed.heights[4U * source.columns + 7U] += 1;
    auto const halo = build_terrain_chunks(changed, &source, original);
    for (std::size_t index = 0U; index < original.size(); ++index) {
        require((halo[index] != original[index]) == (index == 0U || index == 1U),
                "An edit next to a seam must also rebuild the neighboring chunk's normal halo.");
    }
    changed = source;
    changed.lod_error_pixels = 8;
    auto const budget = build_terrain_chunks(changed, &source, original);
    require(budget == original, "Changing only the pixel-error budget must reuse all immutable geometry.");
    changed.uv_tile_m *= 2;
    auto const retiled = build_terrain_chunks(changed, &source, original);
    require(std::ranges::none_of(retiled, [&](auto const& chunk) { return std::ranges::find(original, chunk) != original.end(); }),
            "Changing the shared UV scale must invalidate every affected geometry product.");
}

void strokes() {
    TerrainSource    source{.columns = 33U, .rows = 33U, .width_m = 16, .depth_m = 16, .height_scale_m = 2};
    TerrainBrush     brush{.radius_m = 2, .strength_m = .125F};
    std::array const sparse{TerrainStrokePoint{-6, -2}, TerrainStrokePoint{6, -2}, TerrainStrokePoint{6, 4}};
    std::array const dense{TerrainStrokePoint{-6, -2}, TerrainStrokePoint{-3, -2}, TerrainStrokePoint{-3, -2}, TerrainStrokePoint{0, -2},
                           TerrainStrokePoint{6, -2},  TerrainStrokePoint{6, 1},   TerrainStrokePoint{6, 4}};
    auto             first = source, second = source;
    require(sculpt_terrain_stroke(first, brush, sparse) && sculpt_terrain_stroke(second, brush, dense) && first == second,
            "Identical polylines must produce identical strokes regardless of pointer event segmentation or duplicate events.");
    auto             disconnected = source;
    std::array const points{TerrainStrokePoint{-6, 0}, TerrainStrokePoint{6, 0}};
    std::array const breaks{std::size_t{1}};
    require(sculpt_terrain_stroke(disconnected, brush, points, breaks) && terrain_surface_height(disconnected, -6, 0) > 0 &&
                terrain_surface_height(disconnected, 6, 0) > 0 && terrain_surface_height(disconnected, 0, 0) == 0,
            "The stroke must not interpolate across an interval without a surface hit.");
    auto const disconnected_before = disconnected;
    rejects([&] { sculpt_terrain_stroke(disconnected, brush, points, std::array{points.size()}); },
            "A break after the last point cannot start another segment.");
    require(disconnected == disconnected_before, "Invalid breaks must leave the entire stroke unpublished.");
    TerrainSource triangle{.columns = 2, .rows = 2, .width_m = 2, .depth_m = 2, .height_scale_m = 2, .heights = {0, 2, 4, 12}};
    require(terrain_surface_height(triangle, -.5F, -.5F) == 3 && terrain_surface_height(triangle, .5F, .5F) == 15 &&
                terrain_surface_height(triangle, 1, 1) == 24 && !terrain_surface_height(triangle, 1.01F, 1),
            "The surface query must follow the actual diagonal on both triangles and clip at the terrain boundary.");
    auto         inverse = source;
    TerrainBrush opposite{.x_m = .23F, .z_m = -.47F, .radius_m = 1.7F, .strength_m = .37F};
    require(sculpt_terrain(inverse, opposite), "The nonintegral inverse-dab fixture must change.");
    opposite.mode = TerrainBrushMode::Lower;
    require(sculpt_terrain(inverse, opposite) && std::ranges::all_of(inverse.heights, [](float sample) { return sample == 0; }),
            "Matched additive dabs must cancel exactly at the native float32 source precision, including nonintegral falloffs.");
    auto const       immutable = first;
    std::array const invalid{TerrainStrokePoint{0, 0}, TerrainStrokePoint{std::numeric_limits<float>::infinity(), 1}};
    rejects([&] { sculpt_terrain_stroke(first, brush, invalid); }, "Nonfinite later stroke points must be rejected.");
    require(first == immutable, "An invalid later point must not partially publish an earlier dab.");
    brush.strength_m = 15'000.0F;
    std::array const overflowing{TerrainStrokePoint{0, 0}, TerrainStrokePoint{1, 0}};
    rejects([&] { sculpt_terrain_stroke(source, brush, overflowing); }, "Accumulated heights beyond the source range must be rejected.");
    require(source.heights.empty(), "A failure after applying dabs to a working copy must leave the authored source exactly unchanged.");
    brush = {.radius_m = 2, .strength_m = .125F};
    std::array const outside{TerrainStrokePoint{100, 100}, TerrainStrokePoint{101, 101}};
    require(!sculpt_terrain_stroke(source, brush, outside) && source.heights.empty(),
            "A stroke outside the terrain must remain an exact no-op.");
    brush.radius_m = std::numeric_limits<float>::min();
    rejects([&] { sculpt_terrain_stroke(source, brush, sparse); }, "An impractically dense stroke must be bounded before allocating dabs.");
    require(source.heights.empty(), "Rejected stroke work must not allocate or modify the flat authored field.");
    TerrainSource smooth{.columns = 5U, .rows = 5U, .width_m = 4, .depth_m = 4, .height_scale_m = 1};
    smooth.heights.resize(25U);
    smooth.heights[12U] = 9;
    require(sculpt_terrain(smooth, {.mode = TerrainBrushMode::Smooth, .radius_m = 10, .strength_m = 100}),
            "The smooth fixture must change.");
    for (unsigned z = 1U; z <= 3U; ++z) {
        for (unsigned x = 1U; x <= 3U; ++x) {
            require(smooth.heights[z * 5U + x] == 1, "One smooth dab must read the prior field symmetrically, without traversal feedback.");
        }
    }
    require(sculpt_terrain(source, {.mode = TerrainBrushMode::Lower, .radius_m = 2, .strength_m = 1}) &&
                source.heights[16U * source.columns + 16U] == -.5F,
            "Lowering must preserve signed heights with metre-scaled brush strength.");
    TerrainSource masked{.columns = 9U, .rows = 9U, .width_m = 8, .depth_m = 8, .height_scale_m = 1, .heights = {}};
    auto const    image = std::make_shared<tajs::core::RgbaImage>(tajs::core::RgbaImage{
        .width = 4U, .height = 1U, .pixels = {255, 255, 255, 0, 0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 255}});
    TerrainBrush  textured{.radius_m = 4, .strength_m = 1, .mask = image};
    require(sculpt_terrain(masked, textured) && terrain_surface_height(masked, -2, 0) == 0 && terrain_surface_height(masked, 2, 0) > .5F &&
                terrain_surface_height(masked, 4, 0) == 0,
            "The textured sculpt brush must respect both alpha and luminance without changing the support radius.");
    PaintedMeshSurface painted{.columns = 9U, .rows = 9U};
    textured.mode = TerrainBrushMode::Paint;
    textured.paint_strength = 1;
    std::array<TerrainStrokePoint, 1> const dab{{{0, 0}}};
    EXPECT_FALSE(terrain_stroke_dabs(masked, {.mode = TerrainBrushMode::EraseFoliage}, dab).empty());
    EXPECT_THROW(static_cast<void>(paint_terrain_stroke(painted, masked, {.mode = TerrainBrushMode::EraseFoliage}, dab)),
                 std::invalid_argument);
    require(paint_terrain_stroke(painted, masked, textured, dab) && painted.weights[4U * 9U + 2U] == 0U &&
                painted.weights[4U * 9U + 6U] > 127U,
            "The material brush must apply the same textured weight as sculpting.");
    TerrainSource      grade{.columns = 9U, .rows = 9U, .width_m = 8, .depth_m = 8, .height_scale_m = 2, .heights = {}};
    TerrainSlope const slope{.start = {-2, 0}, .end = {2, 0}, .start_height_m = -2, .end_height_m = 2};
    TerrainBrush const ramp{.mode = TerrainBrushMode::Slope, .radius_m = 1.1F, .strength_m = 200, .slope = slope};
    require(sculpt_terrain_stroke(grade, ramp, std::array{slope.start, slope.end}) && terrain_surface_height(grade, -2, 0) == -2 &&
                terrain_surface_height(grade, -1, 0) == -1 && terrain_surface_height(grade, 0, 0) == 0 &&
                terrain_surface_height(grade, 1, 0) == 1 && terrain_surface_height(grade, 2, 0) == 2 &&
                terrain_surface_height(grade, 1, 2) == 0,
            "The grade brush must interpolate the endpoint heights using horizontal position and keep samples outside its footprint.");
    auto invalid_source = source;
    invalid_source.chunk_cells = 12;
    rejects([&] { validate_terrain(invalid_source); }, "Non-power-of-two chunk dimensions must fail.");
    invalid_source = source;
    invalid_source.lod_error_pixels = std::numeric_limits<float>::quiet_NaN();
    rejects([&] { validate_terrain(invalid_source); }, "Nonfinite error budgets must fail.");
}
} // namespace

TEST(AssetsTerrainGeometry, Contracts) {
    geometry_and_cracks(13U, 11U);
    geometry_and_cracks(19U, 10U);
    geometry_and_cracks(2U, 19U);
    affine_planes_and_reuse();
    strokes();
    std::cout << "Terrain chunks, mixed-LOD seams, conservative metre errors, immutable reuse and atomic strokes passed.\n";
}
