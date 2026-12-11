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
    AssetId       asset;
    TerrainRegion coord;
};
using Grid = std::map<std::pair<int, int>, Region>;

StaticMeshAsset const& require_region(AssetDatabase const& database, AssetId id) {
    auto const* record = database.find(id);
    auto const* mesh = record ? record->get<StaticMeshAsset>() : nullptr;
    if (!mesh || !mesh->terrain) {
        throw std::invalid_argument("Select a native terrain region.");
    }
    return *mesh;
}

Grid collect(EntityWorld const& graph, EntityId origin) {
    Grid grid;
    for (auto id : graph.entities()) {
        auto const* component = graph.try_get<StaticMeshComponent>(id);
        if (component && component->terrain_region && same_terrain_grid(graph, origin, id)) {
            auto coord = *component->terrain_region;
            if (!grid.emplace(std::pair{coord.x, coord.z}, Region{id, component->mesh, coord}).second) {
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

void reconcile(AssetDatabase& database, Grid const& grid, EntityId priority, EntityId last = 0,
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
        auto& dst = work.emplace(std::pair{r.coord.x, r.coord.z}, require_region(database, r.asset)).first->second;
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
    for (auto const& r : order) {
        auto&       next = work.at({r.coord.x, r.coord.z});
        auto const& old = require_region(database, r.asset);
        auto&       source = *next.terrain;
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
        auto const changed = [](PaintedMeshSurface const& a, PaintedMeshSurface const& b) {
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
            // Keep the reconciled samples available to the following region's halo.
            database.replace(r.asset, next);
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
    graph.patch<StaticMeshComponent>(id, [&](auto& mesh) { mesh.terrain_region = coord; });
    graph.set<TransformComponent>(id, {.position = {coord.x * source.width_m, 0, coord.z * source.depth_m}});
}

void translate(TerrainStrokePoint& point, float dx, float dz) {
    point[0] -= dx;
    point[1] -= dz;
}
} // namespace

bool same_terrain_grid(EntityWorld const& graph, EntityId a, EntityId b) {
    if (a == b) {
        return true;
    }
    if (!a || !b || !graph.contains(a) || !graph.contains(b)) {
        return false;
    }
    auto const* first = graph.try_get<StaticMeshComponent>(a);
    auto const* second = graph.try_get<StaticMeshComponent>(b);
    return first && second && first->terrain_region && second->terrain_region &&
           graph.get<ParentComponent>(a).entity == graph.get<ParentComponent>(b).entity;
}

EntityId add_terrain_region(EntityWorld& graph, AssetDatabase& database, EntityId origin, int dx, int dz) {
    auto        staged = graph;
    auto        catalog = database;
    auto const  original = staged.record(origin);
    auto const& placement = staged.get<StaticMeshComponent>(origin);
    auto        mesh = require_region(catalog, placement.mesh);
    auto const  coord = destination(placement.terrain_region.value_or(TerrainRegion{}), dx, dz);
    auto        parent = original.parent;
    if (!placement.terrain_region) {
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
    auto const asset = catalog.create(name, std::move(mesh), L"Meshes/Terrain");
    auto       component = *original.components.static_mesh;
    component.mesh = asset;
    EntityRecord added{.name = name, .id = id, .parent = parent};
    added.components.static_mesh = std::move(component);
    staged.insert(std::move(added));
    place_region(staged, id, coord, source);
    reconcile(catalog, collect(staged, origin), 0, id);
    graph = std::move(staged);
    database = std::move(catalog);
    return id;
}

void unlink_terrain_region(EntityWorld const& graph, AssetDatabase& database, EntityId entity) {
    auto grid = collect(graph, entity);
    std::erase_if(grid, [&](auto const& entry) { return entry.second.id == entity; });
    auto catalog = database;
    reconcile(catalog, grid, 0);
    database = std::move(catalog);
}

void move_terrain_region(EntityWorld& graph, AssetDatabase& database, EntityId entity, int dx, int dz) {
    auto const& mesh = graph.get<StaticMeshComponent>(entity);
    if (!mesh.terrain_region) {
        throw std::invalid_argument("Add a neighboring region first.");
    }
    auto staged = graph;
    auto catalog = database;
    place_region(staged, entity, destination(*mesh.terrain_region, dx, dz), *require_region(database, mesh.mesh).terrain);
    reconcile(catalog, collect(staged, entity), 0, entity);
    graph = std::move(staged);
    database = std::move(catalog);
}

AssetEditResult edit_terrain_regions(EntityWorld const& graph, AssetDatabase& database, AssetEdit const& edit) {
    auto const* target = edit.entity ? graph.try_get<StaticMeshComponent>(edit.entity) : nullptr;
    if (!target || !target->terrain_region) {
        return apply_asset_edit(database, edit);
    }
    if (target->mesh != edit.asset) {
        throw std::invalid_argument("The selected terrain changed.");
    }
    auto const                   grid = collect(graph, edit.entity);
    auto const&                  source = *require_region(database, edit.asset).terrain;
    auto                         catalog = database;
    std::unordered_set<EntityId> affected;
    // Reject distant cells before copying a stroke or rebuilding its per-dab working field.
    TerrainStrokePoint low{}, high{};
    bool const         stroke = edit.operation == AssetOperation::SculptTerrain && edit.terrain_brush;
    if (stroke) {
        auto const& brush = *edit.terrain_brush;
        low = high = edit.terrain_stroke.empty() ? TerrainStrokePoint{brush.x_m, brush.z_m} : edit.terrain_stroke.front();
        auto const expand = [&](TerrainStrokePoint point) {
            for (unsigned axis = 0; axis < 2; ++axis) {
                low[axis] = std::min(low[axis], point[axis]);
                high[axis] = std::max(high[axis], point[axis]);
            }
        };
        for (auto point : edit.terrain_stroke) {
            expand(point);
        }
        if (brush.slope) {
            expand(brush.slope->start);
            expand(brush.slope->end);
        }
    }
    for (auto const& [_, region] : grid) {
        float const dx = (region.coord.x - target->terrain_region->x) * source.width_m;
        float const dz = (region.coord.z - target->terrain_region->z) * source.depth_m;
        if (stroke && region.id != edit.entity) {
            float const x = .5F * source.width_m + edit.terrain_brush->radius_m;
            float const z = .5F * source.depth_m + edit.terrain_brush->radius_m;
            if (dx + x < low[0] || dx - x > high[0] || dz + z < low[1] || dz - z > high[1]) {
                continue;
            }
        }
        auto local = edit;
        if (region.id != edit.entity) {
            local.asset = region.asset;
            local.terrain_stroke_source.reset();
            if (stroke) {
                auto& brush = *local.terrain_brush;
                brush.x_m -= dx;
                brush.z_m -= dz;
                for (auto& point : local.terrain_stroke) {
                    translate(point, dx, dz);
                }
                if (brush.slope) {
                    translate(brush.slope->start, dx, dz);
                    translate(brush.slope->end, dx, dz);
                }
            } else if (edit.operation != AssetOperation::SetTerrainPaintMaterial && edit.operation != AssetOperation::SetMeshSlotMaterial &&
                       !(edit.operation == AssetOperation::SetTerrainParameter && edit.property != "clear_heights")) {
                continue;
            }
        }
        if (edit.operation == AssetOperation::SetTerrainParameter && (edit.property == "width_m" || edit.property == "depth_m")) {
            throw std::invalid_argument("Set region extents before creating a grid. Scale its parent to resize the whole landscape.");
        }
        if (apply_asset_edit(catalog, local).changed) {
            for (int z = -1; z <= 1; ++z) {
                for (int x = -1; x <= 1; ++x) {
                    auto const neighbor = grid.find({region.coord.x + x, region.coord.z + z});
                    if (neighbor != grid.end()) {
                        affected.insert(neighbor->second.id);
                    }
                }
            }
        }
    }
    bool const changed = !affected.empty();
    if (changed) {
        reconcile(catalog, grid, edit.entity, 0, affected);
        database = std::move(catalog);
    }
    return {.selected = edit.asset, .changed = changed, .affects_world = changed};
}
} // namespace tajs::scene
