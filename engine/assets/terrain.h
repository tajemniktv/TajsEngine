#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/core/image_pixels.h"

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

    bool operator==(TerrainSource const&) const = default;
};

enum class TerrainBrushMode { Raise, Lower, Smooth, Flatten };

struct TerrainBrush {
    TerrainBrushMode mode = TerrainBrushMode::Raise;
    float            x_m = 0.0F;
    float            z_m = 0.0F;
    float            radius_m = 4.0F;
    float            strength_m = 0.5F;
    float            target_height_m = 0.0F;
};

void validate_terrain(TerrainSource const& source);
std::shared_ptr<MeshAsset const> build_terrain_mesh(TerrainSource const& source);
TerrainSource resize_terrain(TerrainSource const& source, unsigned columns, unsigned rows);
TerrainSource terrain_from_heightmap(TerrainSource const& settings, core::RgbaImage const& image);
TerrainSource terrain_from_heightmap(TerrainSource const& settings, core::LinearImage const& image);
bool sculpt_terrain(TerrainSource& source, TerrainBrush const& brush);
} // namespace tajs::assets
