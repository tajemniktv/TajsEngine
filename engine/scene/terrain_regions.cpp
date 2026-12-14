#include "engine/scene/world_cells.h"

#include "engine/scene/procedural_authoring.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <stdexcept>

namespace tajs::scene {
namespace {
using namespace assets;
struct Region {
    EntityId      id;
    TerrainRegion coord;
};
using Grid = std::map<std::pair<int, int>, Region>;

// Region reconciliation and the existing procedural editor use catalog entries.
// Stage local data in a private catalog and publish changed immutable payloads
// back to their owning entities before the draft can reach project history.
class TerrainEdits {
public:
    TerrainEdits(EntityWorld const& source, AssetDatabase const& database, bool localize = false)
        : graph(source), catalog(database), localize_(localize) {}

    AssetId asset(EntityId entity) {
        auto const* placement = geometry_component(graph, entity);
        if (!placement) {
            throw std::invalid_argument("Select a native terrain region.");
        }
        if (placement->mesh && !localize_) {
            return placement->mesh;
        }
        auto& id = local_[entity];
        if (!id) {
            auto const source = terrain_data(graph, catalog, entity);
            if (!source) {
                throw std::invalid_argument("Select a native terrain region.");
            }
            // Entity names are neither unique nor valid asset names in general.
            id = new_asset_id();
            catalog.create_with_id(id, asset_id_string(id), *source);
        }
        return id;
    }

    bool publish(EntityWorld& destination, AssetDatabase& database) {
        bool changed = false;
        for (auto const& [entity, id] : local_) {
            auto const& record = *catalog.find(id);
            if (record.revision != 1U) {
                changed = true;
                auto surface = *geometry_component(graph, entity);
                surface.mesh = {};
                if (graph.has<StaticMeshComponent>(entity)) {
                    graph.remove<StaticMeshComponent>(entity);
                }
                graph.set<TerrainComponent>(entity, {std::move(surface), {record.payload_data(), record.get<StaticMeshAsset>()}});
            }
            catalog.erase(id);
        }
        destination = std::move(graph);
        database = std::move(catalog);
        return changed;
    }

    EntityWorld   graph;
    AssetDatabase catalog;

private:
    std::unordered_map<EntityId, AssetId> local_;
    bool                                  localize_;
};

StaticMeshAsset const& require_region(AssetDatabase const& database, AssetId id) {
    auto const* record = database.find(id);
    auto const* mesh = record ? record->get<StaticMeshAsset>() : nullptr;
    if (!mesh || !mesh->terrain) {
        throw std::invalid_argument("Select a native terrain region.");
    }
    return *mesh;
}

Grid collect(EntityWorld const& graph, EntityId origin, EntityId excluded = 0) {
    Grid grid;
    for (auto id : graph.entities()) {
        auto const* component = geometry_component(graph, id);
        if (id != excluded && component && component->terrain_region && same_terrain_grid(graph, origin, id)) {
            auto coord = *component->terrain_region;
            if (!grid.emplace(std::pair{coord.x, coord.z}, Region{id, coord}).second) {
                throw std::invalid_argument("Two regions occupy the same terrain cell.");
            }
        }
    }
    return grid;
}

constexpr std::array<TerrainRegion, 4> directions{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};

std::size_t edge_index(unsigned side, unsigned i, unsigned columns, unsigned rows, unsigned inset = 0) {
    if (side < 2) {
        return i * columns + (side ? columns - 1 - inset : inset);
    }
    return (side == 2 ? inset : rows - 1 - inset) * columns + i;
}

// A corner can be shared by four regions, including diagonals across empty cells.
struct Boundary {
    unsigned                side;
    std::optional<unsigned> corner{}, other_corner{};

    unsigned count(unsigned columns, unsigned rows) const { return corner ? 1U : side < 2 ? rows : columns; }
    std::size_t index(bool other, unsigned i, unsigned columns, unsigned rows) const {
        if (corner) {
            unsigned const c = other ? *other_corner : *corner;
            return (c / 2) * (rows - 1) * columns + (c % 2) * (columns - 1);
        }
        return edge_index(side ^ static_cast<unsigned>(other), i, columns, rows);
    }
    template <class T> void copy(std::vector<T>& destination, std::vector<T> const& source, unsigned columns, unsigned rows) const {
        if (source.empty() && destination.empty()) {
            return;
        }
        for (unsigned i = 0; i < count(columns, rows); ++i) {
            auto const value = source.empty() ? T{} : source[index(true, i, columns, rows)];
            if (destination.empty()) {
                if (value == T{}) {
                    continue;
                }
                destination.resize(static_cast<std::size_t>(columns) * rows);
            }
            destination[index(false, i, columns, rows)] = value;
        }
    }
};

void join(StaticMeshAsset& dst, StaticMeshAsset const& src, Boundary boundary) {
    auto&       a = *dst.terrain;
    auto const& b = *src.terrain;
    if (a.columns != b.columns || a.rows != b.rows || a.width_m != b.width_m || a.depth_m != b.depth_m ||
        a.height_scale_m != b.height_scale_m) {
        throw std::invalid_argument("Neighboring terrain grids must have matching dimensions.");
    }
    boundary.copy(a.heights, b.heights, a.columns, a.rows);
    auto const layer = [&](PaintedMeshSurface& paint, PaintedMeshSurface const& neighbor) {
        if (paint.material == neighbor.material && paint.columns == neighbor.columns && paint.rows == neighbor.rows) {
            boundary.copy(paint.weights, neighbor.weights, paint.columns, paint.rows);
            boundary.copy(paint.override_weights, neighbor.override_weights, paint.columns, paint.rows);
        }
    };
    if (src.paint_modifiers || dst.paint_modifiers) {
        auto const&                           grid = src.paint_modifiers ? *src.paint_modifiers : *dst.paint_modifiers;
        auto const                            columns = grid.columns, rows = grid.rows;
        constexpr std::array<std::uint8_t, 4> neutral{255, 255, 255, 128};
        for (unsigned i = 0; i < boundary.count(columns, rows); ++i) {
            for (unsigned c = 0; c < 4; ++c) {
                auto const value = src.paint_modifiers && !src.paint_modifiers->rgba.empty()
                                       ? src.paint_modifiers->rgba[4 * boundary.index(true, i, columns, rows) + c]
                                       : neutral[c];
                if (!dst.paint_modifiers && value == neutral[c]) {
                    continue;
                }
                if (!dst.paint_modifiers) {
                    dst.paint_modifiers.emplace(PaintedMeshModifiers{.columns = columns, .rows = rows});
                }
                auto& map = *dst.paint_modifiers;
                if (map.columns != columns || map.rows != rows) {
                    throw std::invalid_argument("Region surface maps must have matching resolutions.");
                }
                if (map.rgba.empty()) {
                    map.rgba.resize(4 * columns * rows, 255);
                    for (unsigned j = 3; j < map.rgba.size(); j += 4) {
                        map.rgba[j] = 128;
                    }
                }
                map.rgba[4 * boundary.index(false, i, columns, rows) + c] = value;
            }
        }
    }
    if (dst.paint && src.paint) {
        layer(*dst.paint, *src.paint);
    }
    for (std::size_t i = 0; i < std::min(src.paint_layers.size(), dst.paint_layers.size()); ++i) {
        layer(dst.paint_layers[i], src.paint_layers[i]);
    }
}

void reconcile(TerrainEdits& edits, Grid const& grid, EntityId priority, EntityId last = 0,
               std::unordered_set<EntityId> const& affected = {}) {
    // Each shared sample has one writer. Imported samples win, new/moved regions inherit existing boundaries.
    std::vector<Region> order;
    for (auto const& [_, r] : grid) {
        if (affected.empty() || affected.contains(r.id)) {
            order.push_back(r);
        }
    }
    auto const rank = [&](Region const& r) { return r.id == priority ? 0 : r.id == last ? 2 : 1; };
    std::ranges::stable_sort(order, {}, rank);
    std::map<std::pair<int, int>, StaticMeshAsset> work;
    struct Owner {
        StaticMeshAsset const* mesh;
        unsigned               corner;
    };
    std::map<std::pair<int, int>, Owner> corners;
    for (auto const& r : order) {
        auto& dst = work.emplace(std::pair{r.coord.x, r.coord.z}, require_region(edits.catalog, edits.asset(r.id))).first->second;
        for (unsigned side = 0; side < 4; ++side) {
            auto const delta = directions[side];
            auto const neighbor = work.find({r.coord.x + delta.x, r.coord.z + delta.z});
            if (neighbor != work.end()) {
                join(dst, neighbor->second, {.side = side});
            }
        }
        for (unsigned c = 0; c < 4; ++c) {
            auto key = std::pair{r.coord.x + static_cast<int>(c % 2), r.coord.z + static_cast<int>(c / 2)};
            auto const [owner, first] = corners.try_emplace(key, Owner{&dst, c});
            if (!first) {
                join(dst, *owner->second.mesh, {.side = 0, .corner = c, .other_corner = owner->second.corner});
            }
        }
    }
    // Complete both sides of each shared border before moving any mesh into
    // the catalog. A moved-from neighbor can look like a flat region.
    for (auto const& r : order) {
        auto& source = *work.at({r.coord.x, r.coord.z}).terrain;
        source.uv_origin_m = {r.coord.x * source.width_m, r.coord.z * source.depth_m};
        for (unsigned side = 0; side < 4; ++side) {
            auto const delta = directions[side];
            auto const neighbor = work.find({r.coord.x + delta.x, r.coord.z + delta.z});
            if (neighbor == work.end() && grid.contains({r.coord.x + delta.x, r.coord.z + delta.z})) {
                continue;
            }
            auto& halo = source.halo[side];
            halo.clear();
            if (neighbor != work.end()) {
                auto const& other = *neighbor->second.terrain;
                for (unsigned i = 0; i < (side < 2 ? other.rows : other.columns); ++i) {
                    halo.push_back(other.heights.empty() ? 0.F : other.heights[edge_index(side ^ 1, i, other.columns, other.rows, 1)]);
                }
            }
        }
    }
    for (auto const& r : order) {
        auto&       next = work.at({r.coord.x, r.coord.z});
        auto const  id = edits.asset(r.id);
        auto const& old = require_region(edits.catalog, id);
        auto&       source = *next.terrain;
        auto const  changed = [](PaintedMeshSurface const& a, PaintedMeshSurface const& b) {
            return a.weights != b.weights || a.override_weights != b.override_weights;
        };
        bool paint_changed = next.paint && changed(*next.paint, *old.paint);
        for (std::size_t i = 0; i < next.paint_layers.size(); ++i) {
            paint_changed |= changed(next.paint_layers[i], old.paint_layers[i]);
        }
        bool const modifiers_changed =
            next.paint_modifiers && (!old.paint_modifiers || next.paint_modifiers->rgba != old.paint_modifiers->rgba);
        if (modifiers_changed) {
            rebuild_painted_mesh_modifiers(*next.paint_modifiers);
        }
        bool const geometry_changed = source != *old.terrain;
        if (geometry_changed || paint_changed) {
            auto recipe = std::move(source);
            next.terrain = old.terrain;
            rebuild_terrain_geometry(next, std::move(recipe));
        }
        if (geometry_changed || paint_changed || modifiers_changed) {
            edits.catalog.replace(id, std::move(next));
        }
    }
}

TerrainRegion destination(TerrainRegion origin, int dx, int dz) {
    if ((dx == 0 && dz == 0) || dx < -32768 - origin.x || dx > 32767 - origin.x || dz < -32768 - origin.z || dz > 32767 - origin.z) {
        throw std::invalid_argument("Choose a different region in the signed 16-bit grid.");
    }
    return {origin.x + dx, origin.z + dz};
}

void place_region(EntityWorld& graph, EntityId id, TerrainRegion coord, TerrainSource const& source) {
    if (graph.has<TerrainComponent>(id)) {
        graph.patch<TerrainComponent>(id, [&](auto& terrain) { terrain.surface.terrain_region = coord; });
    } else {
        graph.patch<StaticMeshComponent>(id, [&](auto& mesh) { mesh.terrain_region = coord; });
    }
    graph.set<TransformComponent>(id, {.position = {coord.x * source.width_m, 0, coord.z * source.depth_m}});
}

void translate(TerrainStrokePoint& point, float dx, float dz) {
    point[0] -= dx;
    point[1] -= dz;
}

void bind_local_paint_source(AssetEdit& request, TerrainEdits const& edits, TerrainSource const& source) {
    if (!request.terrain_stroke_source || !request.terrain_brush ||
        (request.terrain_brush->mode != TerrainBrushMode::Paint && request.terrain_brush->mode != TerrainBrushMode::ErasePaint)) {
        return;
    }
    if (request.terrain_stroke_source.get() != &source) {
        throw std::invalid_argument("The terrain paint changed during this stroke.");
    }
    auto const& record = *edits.catalog.find(request.asset);
    request.terrain_stroke_source = {record.payload_data(), &*record.get<StaticMeshAsset>()->terrain};
}

AssetEditResult edit_single_terrain(TerrainEdits& edits, AssetEdit const& request, AssetId shared_asset, EntityWorld& graph,
                                    AssetDatabase& database) {
    auto result = apply_asset_edit(edits.catalog, request);
    if (!result.changed) {
        return result;
    }
    result.level_changed = edits.publish(graph, database);
    if (result.selected == request.asset) {
        result.selected = shared_asset;
    }
    return result;
}

struct StrokeBounds {
    TerrainStrokePoint low, high, reach;

    void include(TerrainStrokePoint point) {
        for (unsigned axis = 0; axis < 2; ++axis) {
            low[axis] = std::min(low[axis], point[axis]);
            high[axis] = std::max(high[axis], point[axis]);
        }
    }

    bool misses_region(float dx, float dz) const {
        return dx + reach[0] < low[0] || dx - reach[0] > high[0] || dz + reach[1] < low[1] || dz - reach[1] > high[1];
    }
};

std::optional<StrokeBounds> stroke_bounds(AssetEdit const& request, TerrainSource const& source) {
    if (request.operation != AssetOperation::SculptTerrain || !request.terrain_brush) {
        return std::nullopt;
    }
    auto const&  brush = *request.terrain_brush;
    auto const   start = request.terrain_stroke.empty() ? TerrainStrokePoint{brush.x_m, brush.z_m} : request.terrain_stroke.front();
    StrokeBounds bounds{start, start, {.5F * source.width_m + brush.radius_m, .5F * source.depth_m + brush.radius_m}};
    for (auto point : request.terrain_stroke) {
        bounds.include(point);
    }
    if (brush.slope) {
        bounds.include(brush.slope->start);
        bounds.include(brush.slope->end);
    }
    return bounds;
}

void offset_stroke(AssetEdit& request, float dx, float dz) {
    auto& brush = *request.terrain_brush;
    brush.x_m -= dx;
    brush.z_m -= dz;
    for (auto& point : request.terrain_stroke) {
        translate(point, dx, dz);
    }
    if (brush.slope) {
        translate(brush.slope->start, dx, dz);
        translate(brush.slope->end, dx, dz);
    }
}

bool affects_grid(AssetEdit const& edit) {
    return edit.operation == AssetOperation::SetTerrainPaintMaterial || edit.operation == AssetOperation::SetMeshSlotMaterial ||
           (edit.operation == AssetOperation::SetTerrainParameter && edit.property != "clear_heights");
}

void include_neighboring_regions(Grid const& grid, TerrainRegion coord, std::unordered_set<EntityId>& affected) {
    for (int z = -1; z <= 1; ++z) {
        for (int x = -1; x <= 1; ++x) {
            auto const neighbor = grid.find({coord.x + x, coord.z + z});
            if (neighbor != grid.end()) {
                affected.insert(neighbor->second.id);
            }
        }
    }
}

bool apply_grid_region_edit(TerrainEdits& edits, AssetEdit const& request, EntityId entity, TerrainStrokePoint offset,
                            std::optional<StrokeBounds> const& bounds) {
    bool const neighboring = entity != request.entity;
    auto const [dx, dz] = offset;
    // Reject distant cells before copying a stroke or rebuilding its per-dab working field.
    if (neighboring && (bounds ? bounds->misses_region(dx, dz) : !affects_grid(request))) {
        return false;
    }
    auto local = request;
    if (neighboring && bounds) {
        offset_stroke(local, dx, dz);
    }
    if (neighboring) {
        local.terrain_stroke_source.reset();
        local.asset = edits.asset(entity);
    }
    if (request.operation == AssetOperation::SetTerrainParameter && (request.property == "width_m" || request.property == "depth_m")) {
        throw std::invalid_argument("Set region extents before creating a grid. Scale its parent to resize the whole landscape.");
    }
    return apply_asset_edit(edits.catalog, local).changed;
}

std::unordered_set<EntityId> edit_grid(TerrainEdits& edits, Grid const& grid, TerrainRegion origin, TerrainSource const& source,
                                       AssetEdit const& request) {
    std::unordered_set<EntityId> affected;
    auto const                   bounds = stroke_bounds(request, source);
    for (auto const& [_, region] : grid) {
        TerrainStrokePoint const offset{(region.coord.x - origin.x) * source.width_m, (region.coord.z - origin.z) * source.depth_m};
        if (apply_grid_region_edit(edits, request, region.id, offset, bounds)) {
            include_neighboring_regions(grid, region.coord, affected);
        }
    }
    return affected;
}
} // namespace

bool same_terrain_grid(EntityWorld const& graph, EntityId a, EntityId b) {
    if (a == b) {
        return true;
    }
    if (!a || !b || !graph.contains(a) || !graph.contains(b)) {
        return false;
    }
    auto const* first = geometry_component(graph, a);
    auto const* second = geometry_component(graph, b);
    return first && second && first->terrain_region && second->terrain_region &&
           graph.get<ParentComponent>(a).entity == graph.get<ParentComponent>(b).entity;
}

AssetId save_terrain_asset(EntityWorld const& graph, AssetDatabase& database, EntityId entity, std::string name,
                           std::filesystem::path folder) {
    auto const data = terrain_data(graph, database, entity);
    if (!data) {
        throw std::invalid_argument("Select a terrain to save.");
    }
    auto asset = *data;
    for (auto const& binding : geometry_component(graph, entity)->materials) {
        auto const slot = std::ranges::find(asset.slots, binding.slot, &MaterialSlot::identifier);
        if (slot != asset.slots.end()) {
            slot->material = binding.material;
        }
    }
    auto source = *asset.terrain;
    source.halo = {};
    source.uv_origin_m = {};
    rebuild_terrain_geometry(asset, std::move(source));
    return database.create(std::move(name), std::move(asset), std::move(folder));
}

EntityId add_terrain_region(EntityWorld& graph, AssetDatabase& database, EntityId origin, int dx, int dz) {
    TerrainEdits edits(graph, database);
    auto&        staged = edits.graph;
    auto const   original = staged.record(origin);
    auto const   asset = terrain_data(graph, database, origin);
    if (!asset) {
        throw std::invalid_argument("Select a native terrain region.");
    }
    auto const placement = *geometry_component(staged, origin);
    auto       mesh = *asset;
    auto const coord = destination(placement.terrain_region.value_or(TerrainRegion{}), dx, dz);
    auto       parent = original.parent;
    if (!placement.terrain_region) {
        // A new grid owns its stitched edges, halos and UV origin. Keep the
        // reusable source and all its other placements independent.
        if (placement.mesh) {
            TerrainComponent local{.surface = placement, .local = asset};
            local.surface.mesh = {};
            staged.remove<StaticMeshComponent>(origin);
            staged.set<TerrainComponent>(origin, std::move(local));
        }
        auto group = original;
        group.id = allocate_entity_id(staged);
        group.name = "Terrain regions";
        group.components = {};
        group.composition.reset();
        parent = staged.insert(std::move(group));
        staged.set<ParentComponent>(origin, {parent});
        place_region(staged, origin, {}, *mesh.terrain);
    }
    auto source = *mesh.terrain;
    mesh.paint_modifiers.reset();
    source.heights.clear();
    source.cutout_cells.clear();
    source.halo = {};
    auto const clear = [](PaintedMeshSurface& layer) {
        layer.weights.clear();
        layer.override_weights.clear();
    };
    if (mesh.paint) {
        clear(*mesh.paint);
    }
    for (auto& layer : mesh.paint_layers) {
        clear(layer);
    }
    rebuild_terrain_geometry(mesh, source);
    auto const id = allocate_entity_id(staged);
    auto const name = std::format("Region {} {} ({})", coord.x, coord.z, id);
    auto       component = placement;
    component.mesh = {};
    EntityRecord added{.name = name, .id = id, .parent = parent};
    added.components.terrain =
        TerrainComponent{.surface = std::move(component), .local = std::make_shared<StaticMeshAsset const>(std::move(mesh))};
    staged.insert(std::move(added));
    place_region(staged, id, coord, source);
    reconcile(edits, collect(staged, origin), 0, id);
    edits.publish(graph, database);
    return id;
}

void unlink_terrain_region(EntityWorld& graph, AssetDatabase& database, EntityId entity) {
    TerrainEdits edits(graph, database);
    reconcile(edits, collect(edits.graph, entity, entity), 0);
    edits.publish(graph, database);
}

void move_terrain_region(EntityWorld& graph, AssetDatabase& database, EntityId entity, int dx, int dz) {
    auto const* mesh = geometry_component(graph, entity);
    auto const  data = terrain_data(graph, database, entity);
    if (!mesh || !mesh->terrain_region || !data) {
        throw std::invalid_argument("Add a neighboring region first.");
    }
    TerrainEdits edits(graph, database);
    place_region(edits.graph, entity, destination(*mesh->terrain_region, dx, dz), *data->terrain);
    reconcile(edits, collect(edits.graph, entity), 0, entity);
    edits.publish(graph, database);
}

AssetEditResult edit_terrain_regions(EntityWorld& graph, AssetDatabase& database, AssetEdit const& edit) {
    auto const* target = edit.entity ? geometry_component(graph, edit.entity) : nullptr;
    if (!target) {
        return apply_asset_edit(database, edit);
    }
    if (edit.asset && target->mesh != edit.asset) {
        throw std::invalid_argument("The selected terrain changed.");
    }
    auto const shared_asset = target->mesh;
    auto const original = terrain_data(graph, database, edit.entity);
    if (!original) {
        throw std::invalid_argument("Select a native terrain region.");
    }
    TerrainEdits edits(graph, database, edit.terrain_stroke_local);
    auto         request = edit;
    request.asset = edits.asset(edit.entity);
    if (!shared_asset || edit.terrain_stroke_local) {
        bind_local_paint_source(request, edits, *original->terrain);
    }
    if (!target->terrain_region || edit.operation == AssetOperation::BakeTerrainMesh) {
        return edit_single_terrain(edits, request, shared_asset, graph, database);
    }
    auto const grid = collect(graph, edit.entity);
    auto const affected = edit_grid(edits, grid, *target->terrain_region, *original->terrain, request);
    if (affected.empty()) {
        return {.selected = edit.asset, .changed = false};
    }
    reconcile(edits, grid, edit.entity, 0, affected);
    return {.selected = edit.asset, .changed = true, .affects_world = true, .level_changed = edits.publish(graph, database)};
}
} // namespace tajs::scene
