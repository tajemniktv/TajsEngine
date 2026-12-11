#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/terrain.h"

#include "engine/assets/asset_database.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace tajs::assets {
namespace {
float sample(TerrainSource const& source, unsigned x, unsigned z) {
    return source.heights.empty() ? 0.0F : source.heights[static_cast<std::size_t>(z) * source.columns + x];
}

float elevation(TerrainSource const& source, unsigned x, unsigned z) { return sample(source, x, z) * source.height_scale_m; }

float coordinate(float index, float extent, unsigned samples) {
    return index * (extent / static_cast<float>(samples - 1U)) - extent * 0.5F;
}

MeshVertex grid_vertex(TerrainSource const& source, unsigned x, unsigned z) {
    auto const  left = x == 0U ? 0U : x - 1U;
    auto const  right = std::min(x + 1U, source.columns - 1U);
    auto const  top = z == 0U ? 0U : z - 1U;
    auto const  bottom = std::min(z + 1U, source.rows - 1U);
    float const step_x = source.width_m / static_cast<float>(source.columns - 1U);
    float const step_z = source.depth_m / static_cast<float>(source.rows - 1U);
    auto const  derivative = [&](unsigned side, unsigned index, bool first, bool last, double low, double high, float step) {
        if (first && !source.halo[side].empty()) {
            low = source.halo[side][index];
            first = false;
        }
        if (last && !source.halo[side + 1].empty()) {
            high = source.halo[side + 1][index];
            last = false;
        }
        return (high - low) * source.height_scale_m / ((first || last ? 1. : 2.) * step);
    };
    double const dx = derivative(0, z, left == x, right == x, sample(source, left, z), sample(source, right, z), step_x);
    double const dz = derivative(2, x, top == z, bottom == z, sample(source, x, top), sample(source, x, bottom), step_z);
    double const normal_length = std::hypot(dx, dz, 1.0);
    double const tangent_length = std::hypot(dx, 1.0);
    float const  world_x = static_cast<float>(x) * step_x;
    float const  world_z = static_cast<float>(z) * step_z;
    return {.position = {world_x - source.width_m * .5F, elevation(source, x, z), world_z - source.depth_m * .5F},
            .normal = {static_cast<float>(-dx / normal_length), static_cast<float>(1.0 / normal_length),
                       static_cast<float>(-dz / normal_length)},
            .uv = {(world_x + source.uv_origin_m[0]) / source.uv_tile_m, (world_z + source.uv_origin_m[1]) / source.uv_tile_m},
            .tangent = {static_cast<float>(1.0 / tangent_length), static_cast<float>(dx / tangent_length), 0, -1},
            .uv1 = {static_cast<float>(x) / static_cast<float>(source.columns - 1U),
                    static_cast<float>(z) / static_cast<float>(source.rows - 1U)}};
}

MeshVertex continuous_vertex(TerrainSource const& source, unsigned x_twice, unsigned z_twice) {
    if ((x_twice & 1U) == 0U && (z_twice & 1U) == 0U) {
        return grid_vertex(source, x_twice / 2U, z_twice / 2U);
    }
    float const      x = static_cast<float>(x_twice) * .5F;
    float const      z = static_cast<float>(z_twice) * .5F;
    auto const       left = std::min(x_twice / 2U, source.columns - 2U);
    auto const       top = std::min(z_twice / 2U, source.rows - 2U);
    std::array const corners{grid_vertex(source, left, top), grid_vertex(source, left + 1U, top), grid_vertex(source, left, top + 1U),
                             grid_vertex(source, left + 1U, top + 1U)};
    float const      world_x = coordinate(x, source.width_m, source.columns);
    float const      world_z = coordinate(z, source.depth_m, source.rows);
    double const     u =
        (static_cast<double>(world_x) - corners[0].position.x) / (static_cast<double>(corners[1].position.x) - corners[0].position.x);
    double const v =
        (static_cast<double>(world_z) - corners[0].position.z) / (static_cast<double>(corners[2].position.z) - corners[0].position.z);
    // Sample the actual full-resolution triangle surface, not a different
    // bilinear surface at the half-cell centres of partial outer chunks.
    std::array<double, 4U> const weights =
        u + v <= 1.0 ? std::array{1.0 - u - v, u, v, 0.0} : std::array{0.0, 1.0 - v, 1.0 - u, u + v - 1.0};
    double height = 0, nx = 0, ny = 0, nz = 0;
    for (unsigned index = 0U; index < corners.size(); ++index) {
        height += weights[index] * corners[index].position.y;
        nx += weights[index] * corners[index].normal.x;
        ny += weights[index] * corners[index].normal.y;
        nz += weights[index] * corners[index].normal.z;
    }
    double const normal_length = std::hypot(nx, ny, nz);
    double const tangent_length = std::hypot(nx, ny);
    return {
        .position = {world_x, static_cast<float>(height), world_z},
        .normal = {static_cast<float>(nx / normal_length), static_cast<float>(ny / normal_length), static_cast<float>(nz / normal_length)},
        .uv = {(source.uv_origin_m[0] + x * (source.width_m / static_cast<float>(source.columns - 1U))) / source.uv_tile_m,
               (source.uv_origin_m[1] + z * (source.depth_m / static_cast<float>(source.rows - 1U))) / source.uv_tile_m},
        .tangent = {static_cast<float>(ny / tangent_length), static_cast<float>(-nx / tangent_length), 0, -1},
        .uv1 = {x / static_cast<float>(source.columns - 1U), z / static_cast<float>(source.rows - 1U)}};
}

void finish_mesh(MeshAsset& mesh) {
    mesh.min = mesh.max = mesh.vertices.front().position;
    for (auto const& vertex : mesh.vertices) {
        mesh.min.x = std::min(mesh.min.x, vertex.position.x);
        mesh.min.y = std::min(mesh.min.y, vertex.position.y);
        mesh.min.z = std::min(mesh.min.z, vertex.position.z);
        mesh.max.x = std::max(mesh.max.x, vertex.position.x);
        mesh.max.y = std::max(mesh.max.y, vertex.position.y);
        mesh.max.z = std::max(mesh.max.z, vertex.position.z);
    }
    mesh.texcoord_mask = 3U;
    mesh.source_mesh_name = "Terrain";
}

std::shared_ptr<MeshAsset const> full_grid(TerrainSource const& source, unsigned first_x, unsigned first_z, unsigned cells_x,
                                           unsigned cells_z) {
    auto mesh = std::make_shared<MeshAsset>();
    mesh->vertices.reserve(static_cast<std::size_t>(cells_x + 1U) * (cells_z + 1U));
    mesh->indices.reserve(static_cast<std::size_t>(cells_x) * cells_z * 6U);
    for (unsigned z = 0U; z <= cells_z; ++z) {
        for (unsigned x = 0U; x <= cells_x; ++x) {
            mesh->vertices.push_back(grid_vertex(source, first_x + x, first_z + z));
            if (x < cells_x && z < cells_z && !terrain_cell_cutout(source, first_x + x, first_z + z)) {
                auto const a = z * (cells_x + 1U) + x;
                auto const b = a + 1U;
                auto const c = a + cells_x + 1U;
                mesh->indices.insert(mesh->indices.end(), {a, c, b, b, c, c + 1U});
            }
        }
    }
    finish_mesh(*mesh);
    return mesh;
}

double cell_error(TerrainSource const& source, unsigned x0, unsigned z0, unsigned x1, unsigned z1, MeshVertex const& centre) {
    double const origin_x = coordinate(static_cast<float>(x0), source.width_m, source.columns);
    double const origin_z = coordinate(static_cast<float>(z0), source.depth_m, source.rows);
    double const origin_y = elevation(source, x0, z0);
    double const dx = (static_cast<double>(elevation(source, x1, z0)) - origin_y) /
                      (coordinate(static_cast<float>(x1), source.width_m, source.columns) - origin_x);
    double const dz = (static_cast<double>(elevation(source, x0, z1)) - origin_y) /
                      (coordinate(static_cast<float>(z1), source.depth_m, source.rows) - origin_z);
    auto const   residual = [&](double x, double y, double z) { return y - (origin_y + dx * (x - origin_x) + dz * (z - origin_z)); };
    double       minimum = residual(centre.position.x, centre.position.y, centre.position.z);
    double       maximum = minimum;
    for (unsigned z = z0; z <= z1; ++z) {
        for (unsigned x = x0; x <= x1; ++x) {
            double const value = residual(coordinate(static_cast<float>(x), source.width_m, source.columns), elevation(source, x, z),
                                          coordinate(static_cast<float>(z), source.depth_m, source.rows));
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
        }
    }
    // Subtract one affine plane from both triangulations. Their residuals are
    // convex combinations of the samples bounded above, so their separation
    // cannot exceed this range, including crossed triangle edges. Sampling only
    // errors at original vertices would not provide that guarantee.
    return maximum - minimum;
}

TerrainMeshLevel coarse_grid(TerrainSource const& source, TerrainChunkGeometry const& chunk, unsigned step) {
    auto                                             mesh = std::make_shared<MeshAsset>();
    std::unordered_map<std::uint64_t, std::uint32_t> vertices;
    auto const                                       vertex = [&](unsigned x_twice, unsigned z_twice) {
        auto const key = (static_cast<std::uint64_t>(x_twice) << 32U) | z_twice;
        auto const [entry, added] = vertices.try_emplace(key, static_cast<std::uint32_t>(mesh->vertices.size()));
        if (added) {
            mesh->vertices.push_back(continuous_vertex(source, x_twice, z_twice));
        }
        return entry->second;
    };
    auto const                 end_x = chunk.first_column + chunk.cell_columns;
    auto const                 end_z = chunk.first_row + chunk.cell_rows;
    double                     maximum_error = 0;
    std::vector<std::uint32_t> perimeter;
    for (unsigned z0 = chunk.first_row; z0 < end_z; z0 += step) {
        auto const z1 = std::min(z0 + step, end_z);
        for (unsigned x0 = chunk.first_column; x0 < end_x; x0 += step) {
            auto const x1 = std::min(x0 + step, end_x);
            perimeter.clear();
            perimeter.push_back(vertex(x0 * 2U, z0 * 2U));
            auto const edge = [&](unsigned ax, unsigned az, unsigned bx, unsigned bz, bool full_edge) {
                unsigned const count = full_edge ? std::max(ax > bx ? ax - bx : bx - ax, az > bz ? az - bz : bz - az) : 1U;
                for (unsigned index = 1U; index <= count; ++index) {
                    auto const x = static_cast<unsigned>(static_cast<int>(ax) + (static_cast<int>(bx) - static_cast<int>(ax)) *
                                                                                    static_cast<int>(index) / static_cast<int>(count));
                    auto const z = static_cast<unsigned>(static_cast<int>(az) + (static_cast<int>(bz) - static_cast<int>(az)) *
                                                                                    static_cast<int>(index) / static_cast<int>(count));
                    perimeter.push_back(vertex(x * 2U, z * 2U));
                }
            };
            edge(x0, z0, x0, z1, x0 == chunk.first_column);
            edge(x0, z1, x1, z1, z1 == end_z);
            edge(x1, z1, x1, z0, x1 == end_x);
            edge(x1, z0, x0, z0, z0 == chunk.first_row);
            perimeter.pop_back();
            auto const centre = vertex(x0 + x1, z0 + z1);
            for (std::size_t index = 0U; index < perimeter.size(); ++index) {
                mesh->indices.insert(mesh->indices.end(), {centre, perimeter[index], perimeter[(index + 1U) % perimeter.size()]});
            }
            maximum_error = std::max(maximum_error, cell_error(source, x0, z0, x1, z1, mesh->vertices[centre]));
        }
    }
    finish_mesh(*mesh);
    float const error =
        maximum_error == 0.0 ? 0.0F : std::nextafter(static_cast<float>(maximum_error), std::numeric_limits<float>::infinity());
    return {.mesh = std::move(mesh), .maximum_error_m = error};
}

bool reusable_chunk(TerrainSource const& source, TerrainSource const& previous, TerrainChunkGeometry const& chunk) {
    if (source.columns != previous.columns || source.rows != previous.rows || source.width_m != previous.width_m ||
        source.depth_m != previous.depth_m || source.height_scale_m != previous.height_scale_m || source.uv_tile_m != previous.uv_tile_m ||
        source.chunk_cells != previous.chunk_cells || source.uv_origin_m != previous.uv_origin_m || source.halo != previous.halo) {
        return false;
    }
    if (!source.cutout_cells.empty() || !previous.cutout_cells.empty()) {
        for (unsigned z = chunk.first_row; z < chunk.first_row + chunk.cell_rows; ++z) {
            for (unsigned x = chunk.first_column; x < chunk.first_column + chunk.cell_columns; ++x) {
                if (terrain_cell_cutout(source, x, z) != terrain_cell_cutout(previous, x, z)) {
                    return false;
                }
            }
        }
    }
    // One sample beyond the chunk is part of its boundary normal stencil.
    unsigned const first_x = chunk.first_column == 0U ? 0U : chunk.first_column - 1U;
    unsigned const first_z = chunk.first_row == 0U ? 0U : chunk.first_row - 1U;
    unsigned const end_x = std::min(chunk.first_column + chunk.cell_columns + 1U, source.columns - 1U);
    unsigned const end_z = std::min(chunk.first_row + chunk.cell_rows + 1U, source.rows - 1U);
    for (unsigned z = first_z; z <= end_z; ++z) {
        for (unsigned x = first_x; x <= end_x; ++x) {
            if (sample(source, x, z) != sample(previous, x, z)) {
                return false;
            }
        }
    }
    return true;
}
} // namespace

std::optional<float> terrain_surface_height(TerrainSource const& source, float x_m, float z_m, bool include_cutouts) {
    if (!(std::abs(x_m) <= source.width_m * .5F && std::abs(z_m) <= source.depth_m * .5F)) {
        return std::nullopt;
    }
    float const x = (x_m / source.width_m + .5F) * static_cast<float>(source.columns - 1U);
    float const z = (z_m / source.depth_m + .5F) * static_cast<float>(source.rows - 1U);
    auto const  column = std::min(static_cast<unsigned>(x), source.columns - 2U);
    auto const  row = std::min(static_cast<unsigned>(z), source.rows - 2U);
    if (!include_cutouts && terrain_cell_cutout(source, column, row)) {
        return std::nullopt;
    }
    double const u = x - column, v = z - row;
    double const b = elevation(source, column + 1U, row), c = elevation(source, column, row + 1U);
    if (u + v <= 1.0) {
        return static_cast<float>((1.0 - u - v) * elevation(source, column, row) + u * b + v * c);
    }
    return static_cast<float>((1.0 - v) * b + (1.0 - u) * c + (u + v - 1.0) * elevation(source, column + 1U, row + 1U));
}

std::shared_ptr<MeshAsset const> build_terrain_mesh(TerrainSource const& source) {
    TAJS_PROFILE_SCOPE_CATEGORY("Terrain.BuildMesh", tajs::diagnostics::Category::Asset);
    validate_terrain(source);
    return full_grid(source, 0U, 0U, source.columns - 1U, source.rows - 1U);
}

std::vector<std::shared_ptr<TerrainChunkGeometry const>>
build_terrain_chunks(TerrainSource const& source, TerrainSource const* previous_source,
                     std::span<std::shared_ptr<TerrainChunkGeometry const> const> previous_chunks) {
    TAJS_PROFILE_SCOPE_CATEGORY("Terrain.BuildChunks", tajs::diagnostics::Category::Asset);
    validate_terrain(source);
    if (previous_source) {
        validate_terrain(*previous_source);
    }
    std::vector<std::shared_ptr<TerrainChunkGeometry const>> result;
    unsigned const                                           columns = (source.columns - 2U) / source.chunk_cells + 1U;
    unsigned const                                           rows = (source.rows - 2U) / source.chunk_cells + 1U;
    result.reserve(static_cast<std::size_t>(columns) * rows);
    for (unsigned z = 0U; z + 1U < source.rows; z += source.chunk_cells) {
        for (unsigned x = 0U; x + 1U < source.columns; x += source.chunk_cells) {
            TerrainChunkGeometry chunk{.first_column = x,
                                       .first_row = z,
                                       .cell_columns = std::min(source.chunk_cells, source.columns - 1U - x),
                                       .cell_rows = std::min(source.chunk_cells, source.rows - 1U - z),
                                       .levels = {}};
            auto const           index = result.size();
            if (previous_source && index < previous_chunks.size() && previous_chunks[index]) {
                auto const& previous = *previous_chunks[index];
                if (previous.first_column == x && previous.first_row == z && previous.cell_columns == chunk.cell_columns &&
                    previous.cell_rows == chunk.cell_rows && reusable_chunk(source, *previous_source, previous)) {
                    result.push_back(previous_chunks[index]);
                    continue;
                }
            }
            chunk.levels.push_back({.mesh = full_grid(source, x, z, chunk.cell_columns, chunk.cell_rows)});
            bool const complete =
                chunk.levels.front().mesh->indices.size() == static_cast<std::size_t>(chunk.cell_columns) * chunk.cell_rows * 6U;
            for (unsigned step = 2U; complete && step / 2U < std::max(chunk.cell_columns, chunk.cell_rows); step *= 2U) {
                auto level = coarse_grid(source, chunk, step);
                if (level.mesh->indices.size() < chunk.levels.back().mesh->indices.size()) {
                    level.maximum_error_m = std::max(level.maximum_error_m, chunk.levels.back().maximum_error_m);
                    chunk.levels.push_back(std::move(level));
                }
            }
            result.push_back(std::make_shared<TerrainChunkGeometry const>(std::move(chunk)));
        }
    }
    return result;
}

void rebuild_terrain_geometry(StaticMeshAsset& asset, TerrainSource source) {
    std::vector<std::shared_ptr<TerrainChunkGeometry const>> previous;
    previous.reserve(asset.primitives.size());
    for (auto const& primitive : asset.primitives) {
        previous.push_back(primitive.terrain_lods);
    }
    auto                             chunks = build_terrain_chunks(source, asset.terrain ? &*asset.terrain : nullptr, previous);
    std::vector<StaticMeshPrimitive> primitives;
    primitives.reserve(chunks.size());
    for (auto& chunk : chunks) {
        primitives.push_back({.mesh = chunk->levels.front().mesh, .terrain_lods = std::move(chunk)});
    }
    asset.primitives = std::move(primitives);
    asset.terrain = std::move(source);
    if (asset.paint)
        rebuild_painted_mesh_mask(*asset.paint, &*asset.terrain);
    for (auto& paint : asset.paint_layers)
        rebuild_painted_mesh_mask(paint, &*asset.terrain);
}
} // namespace tajs::assets
