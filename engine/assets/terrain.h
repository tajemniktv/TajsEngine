#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/core/image_pixels.h"

#include <array>
#include <optional>
#include <span>

namespace tajs::assets {
struct TerrainSource {
    unsigned columns = 65U;
    unsigned rows = 65U;
    float    width_m = 64.0F;
    float    depth_m = 64.0F;
    float    height_scale_m = 8.0F;
    float    uv_tile_m = 8.0F;
    // Empty denotes an exactly flat field. Otherwise one dimensionless sample
    // per grid vertex; sculpting can extend above or below the imported range.
    std::vector<float> heights;

    // Power-of-two cells per chunk. Partial outer chunks retain the original
    // sample grid. Zero screen error explicitly selects full geometry.
    unsigned chunk_cells = 64U;
    float    lod_error_pixels = 2.0F;
    // Empty denotes a continuous surface. A value of one removes both
    // triangles of the corresponding cell in row-major order.
    std::vector<std::uint8_t> cutout_cells{};

    // Signed one-sample halo from adjacent region interiors, ordered -X, +X, -Z, +Z.
    std::array<std::vector<float>, 4> halo{};
    std::array<float, 2>              uv_origin_m{};

    bool operator==(TerrainSource const&) const = default;
};

enum class TerrainBrushMode { Raise, Lower, Smooth, Flatten, Cut, Fill, Slope, Paint, Foliage, ErasePaint, EraseFoliage };

enum class TerrainPaintChannel { Material, Tint, Roughness };

using TerrainStrokePoint = std::array<float, 2U>;

struct TerrainSlope {
    TerrainStrokePoint start, end;
    float              start_height_m, end_height_m;
};

struct TerrainBrush {
    TerrainBrushMode                       mode = TerrainBrushMode::Raise;
    float                                  x_m = 0.0F;
    float                                  z_m = 0.0F;
    float                                  radius_m = 4.0F;
    float                                  strength_m = 0.5F;
    float                                  target_height_m = 0.0F;
    std::optional<TerrainSlope>            slope{};
    float                                  paint_strength = .5F;
    unsigned                               paint_layer = 0U;
    TerrainPaintChannel                    paint_channel = TerrainPaintChannel::Material;
    std::array<float, 3U>                  paint_tint{.5F, .5F, .5F};
    float                                  paint_roughness = .25F;
    std::shared_ptr<core::RgbaImage const> mask{};
};

struct TerrainMeshLevel {
    std::shared_ptr<MeshAsset const> mesh;
    // Conservative vertical separation from the authored piecewise-planar
    // heightfield, in local metres. Boundaries remain exactly full resolution.
    float maximum_error_m = 0;
};

struct TerrainChunkGeometry {
    unsigned                      first_column = 0, first_row = 0;
    unsigned                      cell_columns = 0, cell_rows = 0;
    std::vector<TerrainMeshLevel> levels;
};

struct StaticMeshAsset;

void validate_terrain(TerrainSource const& source);
[[nodiscard]] inline bool terrain_cell_cutout(TerrainSource const& source, unsigned column, unsigned row) {
    return !source.cutout_cells.empty() && source.cutout_cells[static_cast<std::size_t>(row) * (source.columns - 1U) + column] != 0;
}
// The height of the authored fine triangles in local metres for a validated source.
std::optional<float> terrain_surface_height(TerrainSource const& source, float x_m, float z_m, bool include_cutouts = false);
std::shared_ptr<MeshAsset const> build_terrain_mesh(TerrainSource const& source);
std::vector<std::shared_ptr<TerrainChunkGeometry const>>
build_terrain_chunks(TerrainSource const& source, TerrainSource const* previous_source = nullptr,
                     std::span<std::shared_ptr<TerrainChunkGeometry const> const> previous_chunks = {});
// Keeps the ordinary material/collision contract. Unchanged chunks reuse their
// immutable products; the native recipe remains the only authored geometry.
void rebuild_terrain_geometry(StaticMeshAsset& asset, TerrainSource source);
TerrainSource resize_terrain(TerrainSource const& source, unsigned columns, unsigned rows);
TerrainSource terrain_from_heightmap(TerrainSource const& settings, core::RgbaImage const& image);
TerrainSource terrain_from_heightmap(TerrainSource const& settings, core::LinearImage const& image);
bool sculpt_terrain(TerrainSource& source, TerrainBrush const& brush);
std::vector<TerrainStrokePoint> terrain_stroke_dabs(TerrainSource const& source, TerrainBrush const& brush,
                                                    std::span<TerrainStrokePoint const> points, std::span<std::size_t const> breaks = {});
// Resamples the complete polyline at a fixed fraction of brush radius, not at
// pointer-event frequency. The entire stroke has strong exception safety.
// Optional offsets start new paths after the pointer has crossed a gap.
bool sculpt_terrain_stroke(TerrainSource& source, TerrainBrush const& brush, std::span<TerrainStrokePoint const> points,
                           std::span<std::size_t const> breaks = {});
struct PaintedMeshSurface;
bool paint_terrain_stroke(PaintedMeshSurface& paint, TerrainSource const& source, TerrainBrush const& brush,
                          std::span<TerrainStrokePoint const> points, std::span<std::size_t const> breaks = {});
} // namespace tajs::assets
