#include "engine/assets/collision.h"
#include "engine/scene/navigation.h"
#include "engine/scene/navigation_grid.h"

#include "engine/assets/asset_database.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/world_cells.h"
#include "engine/entity_graph/native_graph_json.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <queue>
#include <span>
#include <stdexcept>
#include <utility>

namespace tajs::scene {
namespace {
using namespace DirectX;

constexpr auto no_sample = std::numeric_limits<std::uint32_t>::max();
constexpr auto maximum_columns_per_axis = 256U;
constexpr auto maximum_raster_samples = 8'000'000U;
constexpr auto maximum_column_hits = 128U;
constexpr auto floor_tolerance = .0001F;

NavigationSettings settings_without_bake(NavigationSettings const& settings) {
    return {.bounds = settings.bounds,
            .cell_m = settings.cell_m,
            .agent_height_m = settings.agent_height_m,
            .agent_radius_m = settings.agent_radius_m,
            .step_m = settings.step_m,
            .slope_degrees = settings.slope_degrees,
            .exclusions = settings.exclusions};
}

bool finite(XMFLOAT3 const& value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); }

struct Footprint {
    double left, right, front, back;
};

struct Grid {
    NavigationSettings const& settings;
    unsigned                  columns, rows;

    Footprint footprint(unsigned x, unsigned z) const {
        auto const&  bounds = settings.bounds;
        double const left = bounds.min.x + static_cast<double>(x) * settings.cell_m;
        double const front = bounds.min.z + static_cast<double>(z) * settings.cell_m;
        return {left, std::min(static_cast<double>(bounds.max.x), left + settings.cell_m), front,
                std::min(static_cast<double>(bounds.max.z), front + settings.cell_m)};
    }

    XMFLOAT2 center(unsigned x, unsigned z) const {
        auto const [left, right, front, back] = footprint(x, z);
        return {static_cast<float>(.5 * (left + right)), static_cast<float>(.5 * (front + back))};
    }

    std::array<unsigned, 4> neighbors(unsigned column) const {
        auto const x = column % columns, z = column / columns;
        return {x > 0U ? column - 1U : no_sample, x + 1U < columns ? column + 1U : no_sample, z > 0U ? column - columns : no_sample,
                z + 1U < rows ? column + columns : no_sample};
    }

    unsigned column(unsigned x, unsigned z) const { return z * columns + x; }
};

Grid make_grid(NavigationSettings const& settings) {
    auto const& [low, high] = settings.bounds;
    if (!finite(low) || !finite(high) || !(low.x < high.x && low.y < high.y && low.z < high.z) ||
        !(settings.cell_m >= .05F && settings.cell_m <= 4.F) || !(settings.agent_height_m > 0.F && settings.agent_height_m <= 10.F) ||
        !(settings.agent_radius_m >= 0.F && settings.agent_radius_m <= 4.F) ||
        !(settings.step_m >= 0.F && settings.step_m <= settings.agent_height_m) ||
        !(settings.slope_degrees >= 0.F && settings.slope_degrees < 85.F)) {
        throw std::invalid_argument("Navigation requires finite Scene bounds and valid agent dimensions, step and slope.");
    }
    double const columns = std::ceil((static_cast<double>(high.x) - low.x) / settings.cell_m);
    double const rows = std::ceil((static_cast<double>(high.z) - low.z) / settings.cell_m);
    if (columns > maximum_columns_per_axis || rows > maximum_columns_per_axis) {
        throw std::invalid_argument("Navigation prototype supports up to 256 columns per axis. Use smaller bounds or a larger cell size.");
    }
    if (settings.exclusions.size() > 4096U || std::ranges::any_of(settings.exclusions, [](Bounds const& area) {
            return !finite(area.min) || !finite(area.max) || area.min.x >= area.max.x || area.min.y >= area.max.y ||
                   area.min.z >= area.max.z;
        })) {
        throw std::invalid_argument("Navigation exclusion volumes must have finite, increasing bounds.");
    }
    return {settings, static_cast<unsigned>(columns), static_cast<unsigned>(rows)};
}

XMFLOAT3 world_point(XMFLOAT3 value, FXMMATRIX matrix) {
    XMFLOAT3 result;
    XMStoreFloat3(&result, XMVector3TransformCoord(XMLoadFloat3(&value), matrix));
    if (!finite(result)) {
        throw std::invalid_argument("Navigation collision geometry has a nonfinite world transform.");
    }
    return result;
}

Bounds world_bounds(Bounds bounds, FXMMATRIX matrix) {
    auto const origin = world_point(bounds.min, matrix);
    Bounds     result{origin, origin};
    for (unsigned corner = 1; corner < 8U; ++corner) {
        auto const value = world_point({corner & 1U ? bounds.max.x : bounds.min.x, corner & 2U ? bounds.max.y : bounds.min.y,
                                        corner & 4U ? bounds.max.z : bounds.min.z},
                                       matrix);
        result.min = {std::min(result.min.x, value.x), std::min(result.min.y, value.y), std::min(result.min.z, value.z)};
        result.max = {std::max(result.max.x, value.x), std::max(result.max.y, value.y), std::max(result.max.z, value.z)};
    }
    return result;
}

struct FloorHit {
    float height;
    bool  walkable;
};

struct HeightRange {
    float low, high;
};

struct Column {
    std::vector<FloorHit>    hits;
    std::vector<HeightRange> blocks;
};

// A vertical triangle projects to a line in XZ. Clip to the padded footprint
// so diagonal walls block their covered columns and keep local height limits.
std::optional<HeightRange> wall_range(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c, Footprint footprint, float radius) {
    std::array<XMFLOAT3, 8> points{a, b, c}, clipped{};
    std::size_t             count = 3;
    auto const              clip_axis = [&](float XMFLOAT3::* coordinate, double boundary, double sign) {
        if (count == 0) {
            return;
        }
        std::size_t kept = 0;
        auto        previous = points[count - 1U];
        auto        distance = sign * (previous.*coordinate - boundary);
        for (std::size_t i = 0; i < count; ++i) {
            auto const current = points[i];
            auto const next_distance = sign * (current.*coordinate - boundary);
            if ((distance < 0 && next_distance > 0) || (distance > 0 && next_distance < 0)) {
                auto const t = static_cast<float>(distance / (distance - next_distance));
                clipped[kept++] = {std::lerp(previous.x, current.x, t), std::lerp(previous.y, current.y, t),
                                   std::lerp(previous.z, current.z, t)};
            }
            if (next_distance >= 0) {
                clipped[kept++] = current;
            }
            previous = current;
            distance = next_distance;
        }
        points.swap(clipped);
        count = kept;
    };
    clip_axis(&XMFLOAT3::x, footprint.left - radius, 1);
    clip_axis(&XMFLOAT3::x, footprint.right + radius, -1);
    clip_axis(&XMFLOAT3::z, footprint.front - radius, 1);
    clip_axis(&XMFLOAT3::z, footprint.back + radius, -1);
    if (count == 0) {
        return std::nullopt;
    }
    auto const heights = std::span(points).first(count);
    auto const low = std::ranges::min(heights, {}, &XMFLOAT3::y).y;
    auto const high = std::ranges::max(heights, {}, &XMFLOAT3::y).y;
    return HeightRange{low, high};
}

void add_block(Column& column, HeightRange block) {
    if (column.blocks.size() >= maximum_column_hits) {
        throw std::invalid_argument("Too many overlapping obstacles in the navigation bounds.");
    }
    column.blocks.push_back(block);
}

void check_cancelled(std::stop_token const& stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("Navigation build canceled.");
    }
}

class CollisionRaster {
public:
    CollisionRaster(Grid grid, std::stop_token stop)
        : grid_(grid), slope_cos_(std::cos(XMConvertToRadians(grid.settings.slope_degrees))),
          columns_(static_cast<std::size_t>(grid.columns) * grid.rows), stop_(std::move(stop)) {}

    void mesh(assets::MeshAsset const& mesh, FXMMATRIX matrix) {
        if (mesh.topology != assets::MeshTopology::Triangles || mesh.indices.empty()) {
            return;
        }
        bool const reverse = XMVectorGetX(XMMatrixDeterminant(matrix)) < 0.F;
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3U) {
            if (i % 768U == 0) {
                check_cancelled(stop_);
            }
            triangle(world_point(mesh.vertices[mesh.indices[i]].position, matrix),
                     world_point(mesh.vertices[mesh.indices[i + 1U]].position, matrix),
                     world_point(mesh.vertices[mesh.indices[i + 2U]].position, matrix), reverse);
        }
    }

    void obstacle(Bounds const& bounds) {
        auto const range = navigation::obstacle_columns(grid_.settings, grid_.columns, grid_.rows, bounds);
        visit_columns(range, [&](Column& column, unsigned, unsigned) { add_block(column, {bounds.min.y, bounds.max.y}); });
    }

    std::vector<Column>& columns() { return columns_; }
    [[nodiscard]] std::size_t column_visits() const { return work_; }

private:
    template <class Visit> void for_columns(float min_x, float max_x, float min_z, float max_z, Visit visit) {
        auto const& [low, high] = grid_.settings.bounds;
        if (max_x < low.x || min_x > high.x || max_z < low.z || min_z > high.z) {
            return;
        }
        auto const cell = [&](double value, float origin, unsigned length) {
            return static_cast<unsigned>(std::clamp(std::floor((value - origin) / grid_.settings.cell_m), 0.0, length - 1.0));
        };
        auto const left = cell(min_x, low.x, grid_.columns), right = cell(max_x, low.x, grid_.columns);
        auto const top = cell(min_z, low.z, grid_.rows), bottom = cell(max_z, low.z, grid_.rows);
        visit_columns({left, right + 1U, top, bottom + 1U}, visit);
    }

    template <class Visit> void visit_columns(navigation::ColumnRange range, Visit visit) {
        work_ += range.count();
        if (work_ > maximum_raster_samples) {
            throw std::invalid_argument("The navigation bounds cover too much collision geometry. Use smaller bounds.");
        }
        for (unsigned z = range.front; z < range.back; ++z) {
            for (unsigned x = range.left; x < range.right; ++x) {
                visit(columns_[grid_.column(x, z)], x, z);
            }
        }
    }

    void triangle(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c, bool reverse) {
        double const bx = static_cast<double>(b.x) - a.x, bz = static_cast<double>(b.z) - a.z, by = static_cast<double>(b.y) - a.y;
        double const cx = static_cast<double>(c.x) - a.x, cz = static_cast<double>(c.z) - a.z, cy = static_cast<double>(c.y) - a.y;
        double const normal_y = bz * cx - bx * cz;
        double const length = std::hypot(by * cz - bz * cy, normal_y, bx * cy - by * cx);
        if (length <= 1e-10) {
            return;
        }
        if (std::abs(normal_y) <= 1e-10) {
            auto const radius = grid_.settings.agent_radius_m;
            for_columns(std::min({a.x, b.x, c.x}) - radius, std::max({a.x, b.x, c.x}) + radius, std::min({a.z, b.z, c.z}) - radius,
                        std::max({a.z, b.z, c.z}) + radius, [&](Column& column, unsigned x, unsigned z) {
                            if (auto const block = wall_range(a, b, c, grid_.footprint(x, z), radius)) {
                                add_block(column, *block);
                            }
                        });
            return;
        }
        bool const walkable = (reverse ? -normal_y : normal_y) >= slope_cos_ * length - 1e-10;
        for_columns(std::min({a.x, b.x, c.x}), std::max({a.x, b.x, c.x}), std::min({a.z, b.z, c.z}), std::max({a.z, b.z, c.z}),
                    [&](Column& column, unsigned x, unsigned z) {
                        auto const   point = grid_.center(x, z);
                        double const dx = static_cast<double>(point.x) - a.x, dz = static_cast<double>(point.y) - a.z;
                        double const u = (dz * cx - dx * cz) / normal_y;
                        double const v = (bz * dx - bx * dz) / normal_y;
                        if (u >= -1e-6 && v >= -1e-6 && u + v <= 1.000001) {
                            auto const height = static_cast<float>(a.y + u * by + v * cy);
                            if (height >= grid_.settings.bounds.min.y &&
                                height <= grid_.settings.bounds.max.y + grid_.settings.agent_height_m) {
                                if (column.hits.size() >= maximum_column_hits) {
                                    throw std::invalid_argument("Too many overlapping surfaces in the navigation bounds.");
                                }
                                column.hits.push_back({height, walkable});
                            }
                        }
                    });
    }

    Grid                grid_;
    double              slope_cos_;
    std::vector<Column> columns_;
    std::size_t         work_ = 0;
    std::stop_token     stop_;
};

void raster_entity(CollisionRaster& raster, EntityWorld const& graph, EntityId id, assets::AssetDatabase const& database,
                   EntityTransforms const& transforms) {
    auto const* placement = geometry_component(graph, id);
    auto const* collider = graph.try_get<ColliderComponent>(id);
    if (!collider && (!placement || !placement->collision_enabled)) {
        return;
    }
    auto const matrix = transforms.world(transforms.index(id).value());
    if (collider && collider->kind != ColliderComponent::Kind::Mesh) {
        auto const& size = collider->dimensions_m;
        raster.obstacle(world_bounds({{-.5F * size.x, -.5F * size.y, -.5F * size.z}, {.5F * size.x, .5F * size.y, .5F * size.z}}, matrix));
        return;
    }
    auto const* record = collider ? database.find(collider->mesh) : nullptr;
    auto const* asset = collider ? (record ? record->get<assets::StaticMeshAsset>() : nullptr) : entity_mesh(graph, database, id);
    if (!asset || (!collider && asset->collision == assets::SharedCollision::None)) {
        return;
    }
    auto const collision = assets::require_collision(*asset, collider != nullptr);
    if (!collision)
        return;
    auto const& geometry = collision->geometry;
    if (!collider && asset->collision == assets::SharedCollision::Bounds) {
        raster.obstacle(world_bounds({geometry.minimum, geometry.maximum}, matrix));
        return;
    }
    for (auto const& primitive : geometry.triangles)
        raster.mesh(*primitive.mesh, matrix);
}

template <typename Add> void append_floors(Column& column, NavigationSettings const& settings, Add add) {
    auto& [hits, blocks] = column;
    std::ranges::sort(hits, {}, &FloorHit::height);
    auto next = hits.begin();
    while (next != hits.end()) {
        auto const first = next;
        auto const floor = next->height;
        next = std::find_if(next, hits.end(), [&](FloorHit hit) { return hit.height - floor > floor_tolerance; });
        float const head = floor + settings.agent_height_m;
        if (floor <= settings.bounds.max.y && std::any_of(first, next, [](FloorHit hit) { return hit.walkable; }) &&
            (next == hits.end() || next->height >= head) &&
            std::ranges::none_of(blocks, [&](HeightRange block) { return block.low < head && block.high > floor + floor_tolerance; })) {
            add(floor);
        }
    }
}
} // namespace

NavigationSurface bake_navigation(SceneDocument const& level, assets::AssetDatabase const& database, NavigationSettings const& settings,
                                  std::stop_token stop) {
    check_cancelled(stop);
    auto const grid = make_grid(settings);
    auto       resolved = resolve_scene_instances(level, database);
    evaluate_terrain_anchors(resolved.graph, database);
    auto const&     graph = resolved.graph;
    auto const      transforms = validate_graph(graph);
    CollisionRaster raster(grid, stop);
    for (auto const id : graph.entities()) {
        check_cancelled(stop);
        if (entity_layer_active(graph, id)) {
            raster_entity(raster, graph, id, database, transforms);
        }
    }

    NavigationSurface result;
    result.raster_column_visits_ = raster.column_visits();
    result.settings_ = settings_without_bake(settings);
    result.columns_ = grid.columns;
    result.rows_ = grid.rows;
    result.column_starts_.reserve(raster.columns().size() + 1U);
    for (std::size_t i = 0; i < raster.columns().size(); ++i) {
        check_cancelled(stop);
        result.column_starts_.push_back(static_cast<std::uint32_t>(result.samples_.size()));
        auto const point = grid.center(static_cast<unsigned>(i) % grid.columns, static_cast<unsigned>(i) / grid.columns);
        append_floors(raster.columns()[i], settings, [&](float floor) {
            if (std::ranges::none_of(settings.exclusions, [&](Bounds const& area) {
                    return point.x >= area.min.x && point.x <= area.max.x && point.y >= area.min.z && point.y <= area.max.z &&
                           floor >= area.min.y && floor <= area.max.y;
                })) {
                result.samples_.push_back({static_cast<std::uint32_t>(i), floor});
            }
        });
    }
    result.column_starts_.push_back(static_cast<std::uint32_t>(result.samples_.size()));
    return result;
}

namespace {
class SourceHash {
public:
    void byte(std::uint8_t b) { value_ = (value_ ^ b) * 1099511628211ULL; }
    void integer(std::uint64_t value) {
        for (unsigned i = 0; i != 8; ++i)
            byte(static_cast<std::uint8_t>(value >> (i * 8)));
    }
    void number(float value) { integer(std::bit_cast<std::uint32_t>(value)); }
    void text(std::string const& value) {
        integer(value.size());
        for (unsigned char c : value)
            byte(c);
    }
    [[nodiscard]] std::uint64_t value() const { return value_; }

private:
    std::uint64_t value_ = 14695981039346656037ULL;
};

std::uint64_t navigation_source_key(SceneDocument const& level, assets::AssetDatabase const& database) {
    auto resolved = resolve_scene_instances(level, database);
    evaluate_terrain_anchors(resolved.graph, database);
    SourceHash hash;
    // Bump this when raster semantics change so persisted samples cannot be
    // mistaken for a bake produced by the new algorithm.
    hash.text("navigation-raster-v1");
    if (resolved.graph.scene_projection) {
        // Expanded instances contribute to collision but cannot be saved as an
        // authored graph. Hash their ordered, resolved entity fields directly.
        hash.text("resolved-entities-v1");
        hash.integer(resolved.graph.size());
        for (auto const id : resolved.graph.entities()) {
            hash.text(native_graph_json::encode_entity(resolved.graph.record(id)).dump());
        }
    } else {
        hash.text(native_graph_json::encode(resolved.graph).dump());
    }
    SceneDocument settings;
    settings.navigation = settings_without_bake(*level.navigation);
    hash.text(native_graph_json::encode_scene_settings(settings).dump());
    for (auto const id : resolved.graph.entities()) {
        auto const* collider = resolved.graph.try_get<ColliderComponent>(id);
        auto const* record = collider && collider->kind == ColliderComponent::Kind::Mesh ? database.find(collider->mesh) : nullptr;
        auto const* asset = record ? record->get<assets::StaticMeshAsset>() : entity_mesh(resolved.graph, database, id);
        hash.integer(id);
        // Only box coverage changed. Keep triangle-only bakes valid.
        if (collider ? collider->kind != ColliderComponent::Kind::Mesh : asset && asset->collision == assets::SharedCollision::Bounds) {
            hash.text("navigation-box-v2");
        }
        if (!asset) {
            hash.integer(0);
            continue;
        }
        hash.integer(1);
        hash.integer(static_cast<unsigned>(asset->collision));
        hash.number(asset->collision_padding_m);
        hash.integer(asset->primitives.size());
        for (auto const& primitive : asset->primitives) {
            auto const& mesh = *primitive.mesh;
            hash.integer(static_cast<unsigned>(mesh.topology));
            hash.integer(mesh.vertices.size());
            for (auto const& vertex : mesh.vertices) {
                hash.number(vertex.position.x);
                hash.number(vertex.position.y);
                hash.number(vertex.position.z);
            }
            hash.integer(mesh.indices.size());
            for (auto index : mesh.indices)
                hash.integer(index);
            for (auto value : {mesh.min.x, mesh.min.y, mesh.min.z, mesh.max.x, mesh.max.y, mesh.max.z})
                hash.number(value);
        }
    }
    return hash.value();
}
} // namespace

void validate_navigation_settings(NavigationSettings const& settings) { static_cast<void>(make_grid(settings)); }

std::optional<NavigationSurface> current_navigation(SceneDocument const& level, assets::AssetDatabase const& database) {
    if (!level.navigation || !level.navigation->bake) {
        return std::nullopt;
    }
    auto const        grid = make_grid(*level.navigation);
    auto const        key = navigation_source_key(level, database);
    auto const&       cached = level.navigation->bake;
    std::size_t const columns = static_cast<std::size_t>(grid.columns) * grid.rows;
    if (cached && cached->source_key == key && cached->column_starts.size() == columns + 1U && cached->column_starts.front() == 0U &&
        cached->column_starts.back() == cached->heights.size() && std::ranges::is_sorted(cached->column_starts) &&
        std::ranges::all_of(cached->heights, [](float height) { return std::isfinite(height); })) {
        NavigationSurface surface;
        surface.settings_ = settings_without_bake(*level.navigation);
        surface.columns_ = grid.columns;
        surface.rows_ = grid.rows;
        surface.column_starts_ = cached->column_starts;
        surface.samples_.reserve(cached->heights.size());
        for (std::size_t column = 0; column < columns; ++column) {
            for (auto i = cached->column_starts[column]; i < cached->column_starts[column + 1U]; ++i)
                surface.samples_.push_back({static_cast<std::uint32_t>(column), cached->heights[i]});
        }
        return surface;
    }
    return std::nullopt;
}

NavigationSurface ensure_navigation(SceneDocument& level, assets::AssetDatabase const& database, std::stop_token stop) {
    check_cancelled(stop);
    if (!level.navigation) {
        throw std::invalid_argument("The Scene has no authored navigation settings.");
    }
    if (auto current = current_navigation(level, database)) {
        return std::move(*current);
    }
    auto const     key = navigation_source_key(level, database);
    auto           surface = bake_navigation(level, database, *level.navigation, stop);
    NavigationBake bake{.source_key = key, .column_starts = surface.column_starts_};
    bake.heights.reserve(surface.samples_.size());
    for (auto const& sample : surface.samples_)
        bake.heights.push_back(sample.height);
    level.navigation->bake = std::move(bake);
    return surface;
}

std::vector<XMFLOAT3> NavigationSurface::sample_positions(std::size_t limit) const {
    auto const            count = std::min(limit, samples_.size());
    std::vector<XMFLOAT3> positions;
    positions.reserve(count);
    Grid const grid{settings_, columns_, rows_};
    for (std::size_t i = 0; i < count; ++i) {
        auto const& sample = samples_[i * static_cast<std::uint64_t>(samples_.size()) / count];
        auto const  point = grid.center(sample.column % columns_, sample.column / columns_);
        positions.push_back({point.x, sample.height, point.y});
    }
    return positions;
}

std::vector<XMFLOAT3> NavigationSurface::path(XMFLOAT3 start, XMFLOAT3 goal) const {
    if (samples_.empty()) {
        return {};
    }
    Grid const grid{settings_, columns_, rows_};
    auto const& [low, high] = settings_.bounds;
    auto const nearest = [&](XMFLOAT3 point) {
        if (!finite(point) || point.x < low.x || point.x > high.x || point.z < low.z || point.z > high.z) {
            return no_sample;
        }
        auto const x = std::min(columns_ - 1U, static_cast<unsigned>((point.x - low.x) / settings_.cell_m));
        auto const z = std::min(rows_ - 1U, static_cast<unsigned>((point.z - low.z) / settings_.cell_m));
        auto const column = grid.column(x, z);
        auto       best = no_sample;
        float      distance = std::max(settings_.step_m, settings_.cell_m);
        for (auto id = column_starts_[column]; id < column_starts_[column + 1U]; ++id) {
            if (auto const offset = std::abs(point.y - samples_[id].height); offset <= distance) {
                best = id;
                distance = offset;
            }
        }
        return best;
    };
    auto const first = nearest(start), last = nearest(goal);
    if (first == no_sample || last == no_sample) {
        return {};
    }
    std::vector<std::uint32_t> parents(samples_.size(), no_sample);
    std::queue<std::uint32_t>  pending;
    pending.push(first);
    parents[first] = first;
    auto const visit_column = [&](unsigned adjacent, std::uint32_t id, float height) {
        for (auto next = column_starts_[adjacent]; next < column_starts_[adjacent + 1U]; ++next) {
            if (parents[next] == no_sample && std::abs(samples_[next].height - height) <= settings_.step_m + floor_tolerance) {
                parents[next] = id;
                pending.push(next);
            }
        }
    };
    while (!pending.empty() && parents[last] == no_sample) {
        auto const id = pending.front();
        pending.pop();
        auto const [column, height] = samples_[id];
        for (auto const adjacent : grid.neighbors(column)) {
            if (adjacent != no_sample) {
                visit_column(adjacent, id, height);
            }
        }
    }
    if (parents[last] == no_sample) {
        return {};
    }
    std::vector<XMFLOAT3> result;
    for (auto id = last;; id = parents[id]) {
        auto const [column, height] = samples_[id];
        auto const point = grid.center(column % columns_, column / columns_);
        result.push_back({point.x, height, point.y});
        if (id == first) {
            break;
        }
    }
    std::ranges::reverse(result);
    return result;
}
} // namespace tajs::scene
