#include "engine/scene/procedural_authoring.h"
#include "engine/scene/world_cells.h"

#include "engine/core/units.h"
#include "engine/platform/exr_image.h"
#include "engine/platform/heightmap_image.h"
#include "engine/assets/engine_content.h"

#include <algorithm>
#include <cmath>
#include <set>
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

} // namespace

void edit_sky_parameter(assets::ProceduralSkyParameters& source, std::string_view property, std::optional<std::string> const& value) {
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
    } else if (property == "cloud_coverage") {
        source.cloud_coverage = value ? parse_finite_number(*value) : defaults.cloud_coverage;
    } else if (property == "cloud_height_m") {
        source.cloud_height_m = value ? parse_distance_meters(*value) : defaults.cloud_height_m;
    } else if (property == "cloud_drift_mps") {
        source.cloud_drift_mps = value ? parse_finite_number(*value) : defaults.cloud_drift_mps;
    } else if (property == "star_strength") {
        source.star_strength = value ? parse_finite_number(*value) : defaults.star_strength;
    } else if (property == "night_exposure_ev") {
        source.night_exposure_ev = value ? parse_finite_number(*value) : defaults.night_exposure_ev;
    } else if (property == "ground.r" || property == "ground.g" || property == "ground.b") {
        unsigned const channel = property == "ground.r" ? 0U : property == "ground.g" ? 1U : 2U;
        source.ground_albedo[channel] = value ? parse_finite_number(*value) : defaults.ground_albedo[channel];
    } else {
        throw std::invalid_argument("Unknown procedural sky parameter.");
    }
    assets::validate_procedural_sky(source);
}

assets::StaticMeshAsset create_terrain_data() {
    assets::TerrainSource   recipe;
    auto const              material = assets::engine_material_id;
    assets::StaticMeshAsset mesh{.primitives = {},
                                 .slots = {{.name = "Surface", .material = material, .id = "surface", .source_key = {}}},
                                 .collision = assets::SharedCollision::MeshTriangles};
    assets::rebuild_terrain_geometry(mesh, std::move(recipe));
    return mesh;
}

assets::AssetId create_terrain_asset(assets::AssetDatabase& database, std::string name) {
    return database.create(std::move(name), create_terrain_data());
}

assets::AssetId create_sky_asset(assets::AssetDatabase& database, std::string name) {
    assets::ProceduralSkyParameters recipe;
    return database.create(std::move(name),
                           assets::EnvironmentTextureAsset{.encoded = *assets::procedural_sky_environment(recipe), .sky = recipe},
                           L"Environments");
}

namespace {
AssetEditResult bake_terrain(assets::AssetDatabase& database, AssetEdit const& edit, assets::AssetRecord const& record,
                             assets::StaticMeshAsset const& current) {
    auto baked = current;
    std::erase_if(baked.primitives, [](auto const& primitive) { return primitive.mesh->indices.empty(); });
    if (baked.primitives.empty()) {
        throw std::invalid_argument("Fill part of the terrain before baking its mesh.");
    }
    for (auto& primitive : baked.primitives) {
        primitive.terrain_lods.reset();
    }
    auto const freeze = [&](assets::PaintedMeshSurface& paint) {
        if (paint.slope_enabled) {
            paint.weights = assets::terrain_paint_effective_weights(paint, &*current.terrain);
            paint.override_weights.clear();
            paint.slope_enabled = false;
            assets::rebuild_painted_mesh_mask(paint);
        }
    };
    if (baked.paint)
        freeze(*baked.paint);
    for (auto& paint : baked.paint_layers)
        freeze(paint);
    baked.terrain.reset();
    return {.selected = database.create(edit.value.value_or(record.name + " Mesh"), std::move(baked), record.folder)};
}

AssetEditResult set_paint_material(assets::AssetDatabase& database, AssetEdit const& edit, assets::StaticMeshAsset const& current) {
    auto next = current;
    if (edit.property == "swap") {
        if (!next.paint || next.paint_layers.empty())
            throw std::invalid_argument("Two layers are required to reorder paint.");
        std::swap(*next.paint, next.paint_layers.front());
    } else if (edit.property == "1") {
        if (!next.paint)
            throw std::invalid_argument("Choose the first paint material first.");
        if (next.paint_layers.empty()) {
            if (!edit.reference)
                return {.selected = edit.asset, .changed = false};
            next.paint_layers.push_back({.material = edit.reference, .columns = current.terrain->columns, .rows = current.terrain->rows});
        } else if (!edit.reference) {
            next.paint_layers.clear();
        } else if (next.paint_layers.front().material == edit.reference) {
            return {.selected = edit.asset, .changed = false};
        } else {
            next.paint_layers.front().material = edit.reference;
        }
    } else {
        if (edit.reference == (current.paint ? current.paint->material : assets::AssetId{}))
            return {.selected = edit.asset, .changed = false};
        if (!edit.reference) {
            if (!next.paint_layers.empty()) {
                next.paint = std::move(next.paint_layers.front());
                next.paint_layers.erase(next.paint_layers.begin());
            } else
                next.paint.reset();
        } else if (next.paint)
            next.paint->material = edit.reference;
        else
            next.paint.emplace(
                assets::PaintedMeshSurface{.material = edit.reference, .columns = current.terrain->columns, .rows = current.terrain->rows});
    }
    database.replace(edit.asset, std::move(next));
    return {.selected = edit.asset, .affects_world = true};
}

AssetEditResult import_paint_weights(assets::AssetDatabase& database, AssetEdit const& edit, assets::StaticMeshAsset const& current) {
    bool const second = edit.property == "1";
    if (!current.paint || (second && current.paint_layers.empty()) || !edit.value || edit.value->empty()) {
        throw std::invalid_argument("Choose a paint material and a paint weight image to import.");
    }
    auto const                  path = std::filesystem::path(std::u8string(edit.value->begin(), edit.value->end()));
    auto                        next = current;
    auto&                       paint = second ? next.paint_layers.front() : *next.paint;
    assets::TerrainSource const grid{.columns = paint.columns, .rows = paint.rows, .heights = {}};
    auto const                  samples = assets::terrain_from_heightmap(grid, platform::read_heightmap_image(path));
    std::vector<std::uint8_t>   weights(samples.heights.size());
    std::ranges::transform(samples.heights, weights.begin(),
                           [](float value) { return static_cast<std::uint8_t>(std::lround(255.F * std::clamp(value, 0.F, 1.F))); });
    if (std::ranges::none_of(weights, [](auto weight) { return weight != 0U; })) {
        weights.clear();
    }
    if (weights == paint.weights &&
        (!paint.slope_enabled ||
         (!paint.override_weights.empty() && std::ranges::all_of(paint.override_weights, [](auto v) { return v == 255U; })))) {
        return {.selected = edit.asset, .changed = false};
    }
    paint.weights = std::move(weights);
    if (paint.slope_enabled)
        paint.override_weights.assign(static_cast<std::size_t>(paint.columns) * paint.rows, 255U);
    assets::rebuild_painted_mesh_mask(paint, &*current.terrain);
    database.replace(edit.asset, std::move(next));
    return {.selected = edit.asset, .affects_world = true};
}

AssetEditResult replace_terrain(assets::AssetDatabase& database, assets::AssetId id, assets::StaticMeshAsset const& current,
                                assets::TerrainSource recipe) {
    if (recipe == *current.terrain) {
        return {.selected = id, .changed = false};
    }
    auto next = current;
    assets::rebuild_terrain_geometry(next, std::move(recipe));
    database.replace(id, std::move(next));
    return {.selected = id, .affects_world = true};
}

AssetEditResult paint_terrain(assets::AssetDatabase& database, AssetEdit const& edit, assets::StaticMeshAsset const& current) {
    if (edit.terrain_brush->paint_channel != assets::TerrainPaintChannel::Material) {
        auto next = current;
        if (!next.paint_modifiers)
            next.paint_modifiers.emplace(assets::PaintedMeshModifiers{.columns = current.terrain->columns, .rows = current.terrain->rows});
        auto&      modifiers = *next.paint_modifiers;
        auto       brush = *edit.terrain_brush;
        auto const erase = brush.mode == assets::TerrainBrushMode::ErasePaint;
        brush.mode = assets::TerrainBrushMode::Paint;
        assets::PaintedMeshSurface influence{.material = {}, .columns = modifiers.columns, .rows = modifiers.rows};
        if (!assets::paint_terrain_stroke(influence, *current.terrain, brush, edit.terrain_stroke, edit.terrain_stroke_breaks))
            return {.selected = edit.asset, .changed = false};
        auto rgba = modifiers.rgba;
        if (rgba.empty()) {
            rgba.resize(static_cast<std::size_t>(modifiers.columns) * modifiers.rows * 4U);
            for (std::size_t i = 0; i < rgba.size(); i += 4U) {
                rgba[i] = rgba[i + 1U] = rgba[i + 2U] = 255U;
                rgba[i + 3U] = 128U;
            }
        }
        if (!std::ranges::all_of(brush.paint_tint, [](float v) { return v >= 0.F && v <= 1.F; }) ||
            !(brush.paint_roughness >= -1.F && brush.paint_roughness <= 1.F))
            throw std::invalid_argument("Tint must be between zero and one and roughness offset between -1 and 1.");
        for (std::size_t i = 0U; i < influence.weights.size(); ++i) {
            auto const alpha = influence.weights[i] / 255.F;
            if (brush.paint_channel == assets::TerrainPaintChannel::Tint) {
                for (unsigned c = 0; c < 3U; ++c) {
                    auto const target = erase ? 255.F : brush.paint_tint[c] * 255.F;
                    rgba[i * 4U + c] =
                        static_cast<std::uint8_t>(std::lround(std::lerp(static_cast<float>(rgba[i * 4U + c]), target, alpha)));
                }
            } else {
                auto const target = erase ? 128.F : 128.F + 127.F * brush.paint_roughness;
                rgba[i * 4U + 3U] = static_cast<std::uint8_t>(std::lround(std::lerp(static_cast<float>(rgba[i * 4U + 3U]), target, alpha)));
            }
        }
        bool neutral = true;
        for (std::size_t i = 0U; i < rgba.size(); i += 4U)
            neutral &= rgba[i] == 255U && rgba[i + 1U] == 255U && rgba[i + 2U] == 255U && rgba[i + 3U] == 128U;
        if (neutral)
            rgba.clear();
        if (rgba == modifiers.rgba)
            return {.selected = edit.asset, .changed = false};
        modifiers.rgba = std::move(rgba);
        assets::rebuild_painted_mesh_modifiers(modifiers);
        database.replace(edit.asset, std::move(next));
        return {.selected = edit.asset, .affects_world = true};
    }
    auto const layer = edit.terrain_brush->paint_layer;
    if (!current.paint || layer > current.paint_layers.size()) {
        throw std::invalid_argument("Choose a terrain paint material before painting.");
    }
    if (edit.terrain_stroke_source && edit.terrain_stroke_source.get() != &*current.terrain) {
        throw std::invalid_argument("The terrain paint changed during this stroke.");
    }
    auto  next = current;
    auto& paint = layer == 0U ? *next.paint : next.paint_layers[layer - 1U];
    if (!assets::paint_terrain_stroke(paint, *current.terrain, *edit.terrain_brush, edit.terrain_stroke, edit.terrain_stroke_breaks)) {
        return {.selected = edit.asset, .changed = false};
    }
    database.replace(edit.asset, std::move(next));
    return {.selected = edit.asset, .affects_world = true};
}

AssetEditResult edit_terrain_stroke(assets::AssetDatabase& database, AssetEdit const& edit, assets::StaticMeshAsset const& current) {
    if (!edit.terrain_brush) {
        throw std::invalid_argument("A terrain stroke requires brush settings.");
    }
    if (edit.terrain_stroke_source && *edit.terrain_stroke_source != *current.terrain) {
        throw std::invalid_argument("The terrain changed during this stroke. Start a new stroke on the current heightfield.");
    }
    if (edit.terrain_brush->mode == assets::TerrainBrushMode::Paint || edit.terrain_brush->mode == assets::TerrainBrushMode::ErasePaint) {
        return paint_terrain(database, edit, current);
    }
    auto recipe = *current.terrain;
    if (edit.terrain_stroke.empty()) {
        static_cast<void>(assets::sculpt_terrain(recipe, *edit.terrain_brush));
    } else {
        static_cast<void>(assets::sculpt_terrain_stroke(recipe, *edit.terrain_brush, edit.terrain_stroke, edit.terrain_stroke_breaks));
    }
    return replace_terrain(database, edit.asset, current, std::move(recipe));
}

AssetEditResult import_heightmap(assets::AssetDatabase& database, AssetEdit const& edit, assets::StaticMeshAsset const& current) {
    if (!edit.value || edit.value->empty()) {
        throw std::invalid_argument("Choose a heightmap image to import.");
    }
    auto const path = std::filesystem::path(std::u8string(edit.value->begin(), edit.value->end()));
    return replace_terrain(database, edit.asset, current,
                           assets::terrain_from_heightmap(*current.terrain, platform::read_heightmap_image(path)));
}
} // namespace

AssetEditResult edit_terrain_asset(assets::AssetDatabase& database, AssetEdit const& edit) {
    auto const* record = database.find(edit.asset);
    auto const* current = record ? record->get<assets::StaticMeshAsset>() : nullptr;
    if (!current || !current->terrain) {
        throw std::invalid_argument("Select a generated Terrain asset.");
    }
    switch (edit.operation) {
        case AssetOperation::BakeTerrainMesh:
            return bake_terrain(database, edit, *record, *current);
        case AssetOperation::SetTerrainPaintMaterial:
            return set_paint_material(database, edit, *current);
        case AssetOperation::ImportTerrainPaintWeights:
            return import_paint_weights(database, edit, *current);
        case AssetOperation::SculptTerrain:
            return edit_terrain_stroke(database, edit, *current);
        case AssetOperation::ImportTerrainHeightmap:
            return import_heightmap(database, edit, *current);
        case AssetOperation::SetTerrainParameter: {
            if (edit.property.starts_with("paint0.") || edit.property.starts_with("paint1.")) {
                bool const second = edit.property[5] == '1';
                auto       next = *current;
                if (!next.paint || (second && next.paint_layers.empty()))
                    throw std::invalid_argument("Choose a paint layer first.");
                auto&      paint = second ? next.paint_layers.front() : *next.paint;
                auto const key = edit.property.substr(7);
                if (key == "slope_enabled") {
                    if (!edit.value || (*edit.value != "true" && *edit.value != "false"))
                        throw std::invalid_argument("Choose whether slope blending is enabled.");
                    paint.slope_enabled = *edit.value == "true";
                    if (paint.slope_enabled && paint.override_weights.empty() && !paint.weights.empty())
                        std::ranges::transform(paint.weights, std::back_inserter(paint.override_weights),
                                               [](auto v) { return v ? 255U : 0U; });
                    if (!paint.slope_enabled)
                        paint.override_weights.clear();
                } else if (key == "slope_low")
                    paint.slope_low_degrees = edit.value ? parse_finite_number(*edit.value) : 30.F;
                else if (key == "slope_high")
                    paint.slope_high_degrees = edit.value ? parse_finite_number(*edit.value) : 60.F;
                else
                    throw std::invalid_argument("Unknown paint parameter.");
                assets::rebuild_painted_mesh_mask(paint, &*current->terrain);
                database.replace(edit.asset, std::move(next));
                return {.selected = edit.asset, .affects_world = true};
            }
            auto recipe = *current->terrain;
            terrain_parameter(recipe, edit.property, edit.value);
            return replace_terrain(database, edit.asset, *current, std::move(recipe));
        }
        default:
            throw std::logic_error("Unexpected terrain authoring operation.");
    }
}

void export_terrain_heightmap(assets::AssetDatabase const& database, assets::AssetId asset, std::filesystem::path const& path) {
    auto const* record = database.find(asset);
    auto const* mesh = record ? record->get<assets::StaticMeshAsset>() : nullptr;
    if (!mesh) {
        throw std::invalid_argument("Select a generated Terrain asset.");
    }
    export_terrain_heightmap(*mesh, path);
}

void export_terrain_heightmap(assets::StaticMeshAsset const& mesh, std::filesystem::path const& path) {
    if (!mesh.terrain) {
        throw std::invalid_argument("Select a heightfield.");
    }
    auto const& source = *mesh.terrain;
    auto const  flat =
        source.heights.empty() ? std::vector<float>(static_cast<std::size_t>(source.columns) * source.rows) : std::vector<float>{};
    auto const& samples = source.heights.empty() ? flat : source.heights;
    platform::write_scalar_exr(path, {.width = source.columns, .height = source.rows}, samples);
}

void export_terrain_paint_weights(assets::AssetDatabase const& database, assets::AssetId asset, std::filesystem::path const& path,
                                  unsigned layer) {
    auto const* record = database.find(asset);
    auto const* mesh = record ? record->get<assets::StaticMeshAsset>() : nullptr;
    if (!mesh) {
        throw std::invalid_argument("Select a generated Terrain asset.");
    }
    export_terrain_paint_weights(*mesh, path, layer);
}

void export_terrain_paint_weights(assets::StaticMeshAsset const& mesh, std::filesystem::path const& path, unsigned layer) {
    if (!mesh.terrain || !mesh.paint || layer > 1U || (layer == 1U && mesh.paint_layers.empty())) {
        throw std::invalid_argument("Choose a terrain with a paint material.");
    }
    auto const&        paint = layer == 0U ? *mesh.paint : mesh.paint_layers.front();
    std::vector<float> samples(static_cast<std::size_t>(paint.columns) * paint.rows);
    std::ranges::transform(paint.weights, samples.begin(), [](auto weight) { return static_cast<float>(weight) / 255.F; });
    platform::write_scalar_exr(path, {.width = paint.columns, .height = paint.rows}, samples);
}

namespace {
bool matches_foliage(TerrainFoliageStroke const& stroke, TerrainFoliageInstance const& instance) {
    return instance.terrain == stroke.terrain && instance.mesh == stroke.mesh;
}

bool inside_foliage_dab(assets::TerrainStrokePoint dab, float x, float z, double radius_squared) {
    double const dx = static_cast<double>(x) - dab[0], dz = static_cast<double>(z) - dab[1];
    return dx * dx + dz * dz < radius_squared;
}

// A cell hash keeps authored positions and rotations independent of stroke order.
float foliage_cell_fraction(std::uint64_t state) {
    state = (state ^ (state >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    state = (state ^ (state >> 27U)) * 0x94D049BB133111EBULL;
    return static_cast<float>((state ^ (state >> 31U)) >> 40U) / 16'777'216.F;
}

std::vector<TerrainFoliageInstance> scatter_foliage(std::span<TerrainFoliageInstance const> existing, assets::TerrainSource const& source,
                                                    TerrainFoliageStroke const& stroke, std::span<assets::TerrainStrokePoint const> dabs) {
    std::set<assets::TerrainStrokePoint> occupied;
    for (auto const& instance : existing) {
        if (matches_foliage(stroke, instance)) {
            occupied.insert({instance.x_m, instance.z_m});
        }
    }
    auto const range = [&](float centre, float extent) -> std::pair<int, int> {
        double const low = std::max(-.5 * extent, static_cast<double>(centre) - stroke.radius_m);
        double const high = std::min(.5 * extent, static_cast<double>(centre) + stroke.radius_m);
        if (low > high) {
            return {1, 0};
        }
        return {static_cast<int>(std::floor(low / stroke.spacing_m - .25)), static_cast<int>(std::ceil(high / stroke.spacing_m + .25))};
    };
    auto const                          radius_squared = static_cast<double>(stroke.radius_m) * stroke.radius_m;
    std::vector<TerrainFoliageInstance> added;
    auto const                          add_cell = [&](assets::TerrainStrokePoint dab, int row, int column) {
        auto const  key = ((static_cast<std::uint64_t>(static_cast<std::uint32_t>(row)) << 32U) | static_cast<std::uint32_t>(column)) ^
                          stroke.mesh.low ^ stroke.terrain;
        float const x = (static_cast<float>(column) + (foliage_cell_fraction(key ^ 1U) - .5F) * .5F) * stroke.spacing_m;
        float const z = (static_cast<float>(row) + (foliage_cell_fraction(key ^ 2U) - .5F) * .5F) * stroke.spacing_m;
        if (!inside_foliage_dab(dab, x, z, radius_squared) || !assets::terrain_surface_height(source, x, z) ||
            !occupied.insert({x, z}).second) {
            return;
        }
        if (existing.size() + added.size() >= maximum_level_foliage) {
            throw std::invalid_argument("The Level has reached its foliage instance limit.");
        }
        added.push_back({.terrain = stroke.terrain,
                         .mesh = stroke.mesh,
                         .x_m = x,
                         .z_m = z,
                         .yaw = foliage_cell_fraction(key ^ 3U) * DirectX::XM_2PI,
                         .scale = .8F + .4F * foliage_cell_fraction(key ^ 4U)});
    };
    std::uint64_t work = 0;
    for (auto const dab : dabs) {
        auto const [left, right] = range(dab[0], source.width_m);
        auto const [top, bottom] = range(dab[1], source.depth_m);
        work += static_cast<std::uint64_t>(right - left + 1) * static_cast<std::uint64_t>(bottom - top + 1);
        if (work > 4'000'000U) {
            throw std::invalid_argument("This foliage stroke covers too many cells. Use shorter strokes or more spacing.");
        }
        for (int row = top; row <= bottom; ++row) {
            for (int column = left; column <= right; ++column) {
                add_cell(dab, row, column);
            }
        }
    }
    return added;
}
} // namespace

static bool edit_region_foliage(LevelDocument& document, assets::AssetDatabase const& database, TerrainFoliageStroke const& stroke) {
    auto const* ground = entity_mesh(document, database, stroke.terrain);
    auto const* flora_record = database.find(stroke.mesh);
    auto const* flora = flora_record ? flora_record->get<assets::StaticMeshAsset>() : nullptr;
    if (!ground || !ground->terrain || !flora || flora->terrain || stroke.terrain >= first_composition_entity_id) {
        throw std::invalid_argument("Foliage needs a terrain placed in the Level and a regular static mesh to paint.");
    }
    if (!(stroke.spacing_m >= .25F && stroke.spacing_m <= 100'000.F)) {
        throw std::invalid_argument("Foliage spacing must be between 0.25 m and 100 km.");
    }
    auto const& source = *ground->terrain;
    auto const  dabs = assets::terrain_stroke_dabs(source, {.radius_m = stroke.radius_m}, stroke.points, stroke.breaks);
    if (stroke.erase) {
        auto const radius_squared = static_cast<double>(stroke.radius_m) * stroke.radius_m;
        return std::erase_if(document.foliage, [&](auto const& instance) {
                   return matches_foliage(stroke, instance) && std::ranges::any_of(dabs, [&](auto const& dab) {
                              return inside_foliage_dab(dab, instance.x_m, instance.z_m, radius_squared);
                          });
               }) != 0;
    }
    auto added = scatter_foliage(document.foliage, source, stroke, dabs);
    if (added.empty()) {
        return false;
    }
    if (added.size() > first_composition_entity_id - document.next_entity_id) {
        throw std::overflow_error("The Level has exhausted its entity identities.");
    }
    std::ranges::sort(added,
                      [](auto const& left, auto const& right) { return std::pair{left.z_m, left.x_m} < std::pair{right.z_m, right.x_m}; });
    document.foliage.reserve(document.foliage.size() + added.size());
    for (auto& instance : added) {
        instance.id = allocate_entity_id(document);
        document.foliage.push_back(std::move(instance));
    }
    return true;
}

bool edit_terrain_foliage(LevelDocument& document, assets::AssetDatabase const& database, TerrainFoliageStroke const& stroke) {
    auto const* placement = geometry_component(document, stroke.terrain);
    if (!placement || !placement->terrain_region) {
        return edit_region_foliage(document, database, stroke);
    }
    auto       staged = document;
    bool       changed = false;
    auto const origin = document.get<TransformComponent>(stroke.terrain).position;
    for (auto id : document.entities()) {
        if (!same_terrain_grid(document, id, stroke.terrain)) {
            continue;
        }
        auto const                              offset = document.get<TransformComponent>(id).position;
        std::vector<assets::TerrainStrokePoint> points(stroke.points.begin(), stroke.points.end());
        for (auto& point : points) {
            point[0] += origin.x - offset.x;
            point[1] += origin.z - offset.z;
        }
        auto local = stroke;
        local.terrain = id;
        local.points = points;
        changed |= edit_region_foliage(staged, database, local);
    }
    if (changed) {
        document = std::move(staged);
    }
    return changed;
}

AssetEditResult edit_sky_asset(assets::AssetDatabase& database, AssetEdit const& edit) {
    auto const* record = database.find(edit.asset);
    auto const* current = record ? record->get<assets::EnvironmentTextureAsset>() : nullptr;
    if (!current || !current->sky) {
        throw std::invalid_argument("Select a generated Sky asset.");
    }
    auto recipe = *current->sky;
    edit_sky_parameter(recipe, edit.property, edit.value);
    if (recipe == *current->sky) {
        return {.selected = edit.asset, .changed = false};
    }
    bool const reuse_hdr = assets::procedural_sky_bake_key(recipe) == assets::procedural_sky_bake_key(*current->sky);
    auto       encoded = reuse_hdr ? current->encoded : *assets::procedural_sky_environment(recipe);
    database.replace(edit.asset, assets::EnvironmentTextureAsset{.encoded = std::move(encoded), .sky = recipe});
    return {.selected = edit.asset, .affects_world = true};
}
} // namespace tajs::scene
