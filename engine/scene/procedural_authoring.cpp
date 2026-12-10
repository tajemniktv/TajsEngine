#include "engine/scene/procedural_authoring.h"

#include "engine/core/units.h"
#include "engine/platform/exr_image.h"
#include "engine/platform/heightmap_image.h"
#include "engine/scene/primitive_authoring.h"

#include <cmath>
#include <stdexcept>

namespace tajs::scene {
namespace {
unsigned grid_dimension(std::string_view value, unsigned minimum, unsigned maximum) {
    auto const number = parse_finite_number(value);
    if (number < static_cast<float>(minimum) || number > static_cast<float>(maximum) || std::floor(number) != number) {
        throw std::invalid_argument("Enter a whole sample count within the supported range.");
    }
    return static_cast<unsigned>(number);
}

void terrain_parameter(assets::TerrainSource& source, std::string_view property, std::optional<std::string> const& value) {
    assets::TerrainSource const defaults;
    if (property == "columns" || property == "rows") {
        auto const count = value ? grid_dimension(*value, 2U, 1025U) : (property == "columns" ? defaults.columns : defaults.rows);
        source = assets::resize_terrain(source, property == "columns" ? count : source.columns, property == "rows" ? count : source.rows);
    } else if (property == "width_m") {
        source.width_m = value ? parse_distance_meters(*value) : defaults.width_m;
    } else if (property == "depth_m") {
        source.depth_m = value ? parse_distance_meters(*value) : defaults.depth_m;
    } else if (property == "height_scale_m") {
        source.height_scale_m = value ? parse_distance_meters(*value) : defaults.height_scale_m;
    } else if (property == "uv_tile_m") {
        source.uv_tile_m = value ? parse_distance_meters(*value) : defaults.uv_tile_m;
    } else if (property == "chunk_cells") {
        source.chunk_cells = value ? grid_dimension(*value, 8U, 1024U) : defaults.chunk_cells;
    } else if (property == "lod_error_pixels") {
        source.lod_error_pixels = value ? parse_finite_number(*value) : defaults.lod_error_pixels;
    } else if (property == "clear_heights") {
        source.heights.clear();
    } else {
        throw std::invalid_argument("Unknown terrain parameter.");
    }
    assets::validate_terrain(source);
}

void sky_parameter(assets::ProceduralSkyParameters& source, std::string_view property, std::optional<std::string> const& value) {
    assets::ProceduralSkyParameters const defaults;
    if (property == "width" || property == "height") {
        bool const width = property == "width";
        auto const count =
            value ? grid_dimension(*value, width ? 16U : 8U, width ? 1024U : 512U) : (width ? defaults.width : defaults.height);
        (width ? source.width : source.height) = count;
    } else if (property == "rayleigh_density") {
        source.rayleigh_density = value ? parse_finite_number(*value) : defaults.rayleigh_density;
    } else if (property == "mie_density") {
        source.mie_density = value ? parse_finite_number(*value) : defaults.mie_density;
    } else if (property == "mie_anisotropy") {
        source.mie_anisotropy = value ? parse_finite_number(*value) : defaults.mie_anisotropy;
    } else if (property == "ozone_density") {
        source.ozone_density = value ? parse_finite_number(*value) : defaults.ozone_density;
    } else if (property == "multiple_scattering") {
        if (value && *value != "true" && *value != "false") {
            throw std::invalid_argument("Multiple scattering must be true or false.");
        }
        source.multiple_scattering = value ? *value == "true" : defaults.multiple_scattering;
    } else if (property == "observer_altitude_m") {
        source.observer_altitude_m = value ? parse_distance_meters(*value) : defaults.observer_altitude_m;
    } else if (property == "ground.r" || property == "ground.g" || property == "ground.b") {
        unsigned const channel = property == "ground.r" ? 0U : property == "ground.g" ? 1U : 2U;
        source.ground_albedo[channel] = value ? parse_finite_number(*value) : defaults.ground_albedo[channel];
    } else {
        throw std::invalid_argument("Unknown procedural sky parameter.");
    }
    assets::validate_procedural_sky(source);
}
} // namespace

assets::AssetId create_terrain_asset(assets::AssetDatabase& database, std::string name) {
    assets::TerrainSource   recipe;
    auto const              material = ensure_default_material_asset(database);
    assets::StaticMeshAsset mesh{.primitives = {},
                                 .slots = {{.name = "Surface", .material = material, .id = "surface", .source_key = {}}},
                                 .collision = assets::SharedCollision::MeshTriangles};
    assets::rebuild_terrain_geometry(mesh, std::move(recipe));
    return database.create(std::move(name), std::move(mesh), L"Meshes/Terrain");
}

assets::AssetId create_sky_asset(assets::AssetDatabase& database, std::string name) {
    assets::ProceduralSkyParameters recipe;
    return database.create(std::move(name),
                           assets::EnvironmentTextureAsset{.encoded = *assets::procedural_sky_environment(recipe), .sky = recipe},
                           L"Environments");
}

AssetEditResult edit_terrain_asset(assets::AssetDatabase& database, AssetEdit const& edit) {
    auto const* record = database.find(edit.asset);
    auto const* current = record ? record->get<assets::StaticMeshAsset>() : nullptr;
    if (!current || !current->terrain) {
        throw std::invalid_argument("Select a generated Terrain asset.");
    }
    if (edit.operation == AssetOperation::BakeTerrainMesh) {
        auto baked = *current;
        std::erase_if(baked.primitives, [](auto const& primitive) { return primitive.mesh->indices.empty(); });
        if (baked.primitives.empty()) {
            throw std::invalid_argument("Fill part of the terrain before baking its mesh.");
        }
        for (auto& primitive : baked.primitives) {
            primitive.terrain_lods.reset();
        }
        baked.terrain.reset();
        return {.selected = database.create(edit.value.value_or(record->name + " Mesh"), std::move(baked), record->folder)};
    }
    if (edit.operation == AssetOperation::SetTerrainPaintMaterial) {
        if (edit.reference == (current->paint ? current->paint->material : assets::AssetId{})) {
            return {.selected = edit.asset, .changed = false};
        }
        auto next = *current;
        if (edit.reference) {
            if (next.paint) {
                next.paint->material = edit.reference;
            } else {
                next.paint.emplace(assets::PaintedMeshSurface{
                    .material = edit.reference, .columns = current->terrain->columns, .rows = current->terrain->rows});
            }
        } else {
            next.paint.reset();
        }
        database.replace(edit.asset, std::move(next));
        return {.selected = edit.asset, .affects_world = true};
    }
    auto recipe = *current->terrain;
    switch (edit.operation) {
        case AssetOperation::SetTerrainParameter:
            terrain_parameter(recipe, edit.property, edit.value);
            break;
        case AssetOperation::SculptTerrain:
            if (!edit.terrain_brush) {
                throw std::invalid_argument("A terrain stroke requires brush settings.");
            }
            if (edit.terrain_stroke_source && *edit.terrain_stroke_source != recipe) {
                throw std::invalid_argument("The terrain changed during this stroke. Start a new stroke on the current heightfield.");
            }
            if (edit.terrain_brush->mode == assets::TerrainBrushMode::Paint ||
                edit.terrain_brush->mode == assets::TerrainBrushMode::ErasePaint) {
                if (!current->paint) {
                    throw std::invalid_argument("Choose a terrain paint material before painting.");
                }
                if (edit.terrain_stroke_source && edit.terrain_stroke_source.get() != &*current->terrain) {
                    throw std::invalid_argument("The terrain paint changed during this stroke.");
                }
                auto next = *current;
                if (!assets::paint_terrain_stroke(*next.paint, recipe, *edit.terrain_brush, edit.terrain_stroke,
                                                  edit.terrain_stroke_breaks)) {
                    return {.selected = edit.asset, .changed = false};
                }
                database.replace(edit.asset, std::move(next));
                return {.selected = edit.asset, .affects_world = true};
            }
            if (edit.terrain_stroke.empty()) {
                static_cast<void>(assets::sculpt_terrain(recipe, *edit.terrain_brush));
            } else {
                static_cast<void>(
                    assets::sculpt_terrain_stroke(recipe, *edit.terrain_brush, edit.terrain_stroke, edit.terrain_stroke_breaks));
            }
            break;
        case AssetOperation::ImportTerrainHeightmap: {
            if (!edit.value || edit.value->empty()) {
                throw std::invalid_argument("Choose a heightmap image to import.");
            }
            auto const path = std::filesystem::path(std::u8string(edit.value->begin(), edit.value->end()));
            recipe = assets::terrain_from_heightmap(recipe, platform::read_heightmap_image(path));
            break;
        }
        default:
            throw std::logic_error("Unexpected terrain authoring operation.");
    }
    if (recipe == *current->terrain) {
        return {.selected = edit.asset, .changed = false};
    }
    auto next = *current;
    assets::rebuild_terrain_geometry(next, std::move(recipe));
    database.replace(edit.asset, std::move(next));
    return {.selected = edit.asset, .affects_world = true};
}

void export_terrain_heightmap(assets::AssetDatabase const& database, assets::AssetId asset, std::filesystem::path const& path) {
    auto const* record = database.find(asset);
    auto const* mesh = record ? record->get<assets::StaticMeshAsset>() : nullptr;
    if (!mesh || !mesh->terrain) {
        throw std::invalid_argument("Select a generated Terrain asset.");
    }
    auto const& source = *mesh->terrain;
    auto const  flat =
        source.heights.empty() ? std::vector<float>(static_cast<std::size_t>(source.columns) * source.rows) : std::vector<float>{};
    auto const& samples = source.heights.empty() ? flat : source.heights;
    platform::write_scalar_exr(path, {.width = source.columns, .height = source.rows}, samples);
}

AssetEditResult edit_sky_asset(assets::AssetDatabase& database, AssetEdit const& edit) {
    auto const* record = database.find(edit.asset);
    auto const* current = record ? record->get<assets::EnvironmentTextureAsset>() : nullptr;
    if (!current || !current->sky) {
        throw std::invalid_argument("Select a generated Sky asset.");
    }
    auto recipe = *current->sky;
    sky_parameter(recipe, edit.property, edit.value);
    if (recipe == *current->sky) {
        return {.selected = edit.asset, .changed = false};
    }
    database.replace(edit.asset, assets::EnvironmentTextureAsset{.encoded = *assets::procedural_sky_environment(recipe), .sky = recipe});
    return {.selected = edit.asset, .affects_world = true};
}
} // namespace tajs::scene
