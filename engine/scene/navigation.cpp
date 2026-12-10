#include "engine/scene/navigation.h"

#include "engine/assets/asset_database.h"
#include "engine/scene/composition.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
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

bool finite(XMFLOAT3 const& value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); }

struct Grid {
    NavigationSettings const& settings;
    unsigned                  columns, rows;

    XMFLOAT2 center(unsigned x, unsigned z) const {
        auto const&  bounds = settings.bounds;
        double const left = bounds.min.x + static_cast<double>(x) * settings.cell_m;
        double const front = bounds.min.z + static_cast<double>(z) * settings.cell_m;
        return {static_cast<float>(.5 * (left + std::min(static_cast<double>(bounds.max.x), left + settings.cell_m))),
                static_cast<float>(.5 * (front + std::min(static_cast<double>(bounds.max.z), front + settings.cell_m)))};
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
        throw std::invalid_argument("Navigation requires finite Level bounds and valid agent dimensions, step and slope.");
    }
    double const columns = std::ceil((static_cast<double>(high.x) - low.x) / settings.cell_m);
    double const rows = std::ceil((static_cast<double>(high.z) - low.z) / settings.cell_m);
    if (columns > maximum_columns_per_axis || rows > maximum_columns_per_axis) {
        throw std::invalid_argument("Navigation prototype supports up to 256 columns per axis. Use smaller bounds or a larger cell size.");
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

class CollisionRaster {
public:
    explicit CollisionRaster(Grid grid)
        : grid_(grid), slope_cos_(std::cos(XMConvertToRadians(grid.settings.slope_degrees))),
          columns_(static_cast<std::size_t>(grid.columns) * grid.rows) {}

    void mesh(assets::MeshAsset const& mesh, FXMMATRIX matrix) {
        if (mesh.topology != assets::MeshTopology::Triangles || mesh.indices.empty()) {
            return;
        }
        bool const reverse = XMVectorGetX(XMMatrixDeterminant(matrix)) < 0.F;
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3U) {
            triangle(world_point(mesh.vertices[mesh.indices[i]].position, matrix),
                     world_point(mesh.vertices[mesh.indices[i + 1U]].position, matrix),
                     world_point(mesh.vertices[mesh.indices[i + 2U]].position, matrix), reverse);
        }
    }

    void obstacle(Bounds bounds) {
        float const radius = grid_.settings.agent_radius_m;
        bounds.min.x -= radius;
        bounds.min.z -= radius;
        bounds.max.x += radius;
        bounds.max.z += radius;
        for_columns(bounds.min.x, bounds.max.x, bounds.min.z, bounds.max.z, [&](Column& column, XMFLOAT2 point) {
            if (point.x >= bounds.min.x && point.x <= bounds.max.x && point.y >= bounds.min.z && point.y <= bounds.max.z) {
                if (column.blocks.size() >= maximum_column_hits) {
                    throw std::invalid_argument("Too many overlapping obstacles in the navigation bounds.");
                }
                column.blocks.push_back({bounds.min.y, bounds.max.y});
            }
        });
    }

    std::vector<Column>& columns() { return columns_; }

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
        work_ += static_cast<std::size_t>(right - left + 1U) * (bottom - top + 1U);
        if (work_ > maximum_raster_samples) {
            throw std::invalid_argument("The navigation bounds cover too much collision geometry. Use smaller bounds.");
        }
        for (unsigned z = top; z <= bottom; ++z) {
            for (unsigned x = left; x <= right; ++x) {
                visit(columns_[grid_.column(x, z)], grid_.center(x, z));
            }
        }
    }

    void triangle(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c, bool reverse) {
        double const bx = static_cast<double>(b.x) - a.x, bz = static_cast<double>(b.z) - a.z, by = static_cast<double>(b.y) - a.y;
        double const cx = static_cast<double>(c.x) - a.x, cz = static_cast<double>(c.z) - a.z, cy = static_cast<double>(c.y) - a.y;
        double const normal_y = bz * cx - bx * cz;
        if (std::abs(normal_y) <= 1e-10) {
            return;
        }
        double const length = std::hypot(by * cz - bz * cy, normal_y, bx * cy - by * cx);
        bool const   walkable = (reverse ? -normal_y : normal_y) >= slope_cos_ * length - 1e-10;
        for_columns(std::min({a.x, b.x, c.x}), std::max({a.x, b.x, c.x}), std::min({a.z, b.z, c.z}), std::max({a.z, b.z, c.z}),
                    [&](Column& column, XMFLOAT2 point) {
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
};
} // namespace

NavigationSurface bake_navigation(LevelDocument const& level, assets::AssetDatabase const& database, NavigationSettings const& settings) {
    auto const      grid = make_grid(settings);
    auto const      resolved = resolve_compositions(level, database);
    auto const&     graph = resolved.graph;
    auto const      transforms = validate_graph(graph);
    CollisionRaster raster(grid);
    for (auto const id : graph.entities()) {
        auto const* placement = graph.try_get<StaticMeshComponent>(id);
        auto const* collider = graph.try_get<ColliderComponent>(id);
        if (!collider && !placement) {
            continue;
        }
        auto const matrix = transforms.world(transforms.index(id).value());
        if (collider && collider->kind != ColliderComponent::Kind::Mesh) {
            auto const& size = collider->dimensions_m;
            raster.obstacle(
                world_bounds({{-.5F * size.x, -.5F * size.y, -.5F * size.z}, {.5F * size.x, .5F * size.y, .5F * size.z}}, matrix));
            continue;
        }
        auto const  asset_id = collider ? collider->mesh : placement->mesh;
        auto const* record = asset_id ? database.find(asset_id) : nullptr;
        auto const* asset = record ? record->get<assets::StaticMeshAsset>() : nullptr;
        if (!asset || (!collider && asset->collision == assets::SharedCollision::None)) {
            continue;
        }
        if (!collider && asset->collision == assets::SharedCollision::Bounds) {
            if (auto const collision = assets::shared_collision_geometry(*asset)) {
                raster.obstacle(world_bounds({collision->minimum, collision->maximum}, matrix));
            }
            continue;
        }
        // Static mesh primitives retain fine authored topology, including terrain cutouts.
        for (auto const& primitive : asset->primitives) {
            raster.mesh(*primitive.mesh, matrix);
        }
    }

    NavigationSurface result;
    result.settings_ = settings;
    result.columns_ = grid.columns;
    result.rows_ = grid.rows;
    result.column_starts_.reserve(raster.columns().size() + 1U);
    for (std::size_t i = 0; i < raster.columns().size(); ++i) {
        result.column_starts_.push_back(static_cast<std::uint32_t>(result.samples_.size()));
        auto& [hits, blocks] = raster.columns()[i];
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
                result.samples_.push_back({static_cast<std::uint32_t>(i), floor});
            }
        }
    }
    result.column_starts_.push_back(static_cast<std::uint32_t>(result.samples_.size()));
    return result;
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
    while (!pending.empty() && parents[last] == no_sample) {
        auto const id = pending.front();
        pending.pop();
        auto const [column, height] = samples_[id];
        int const x = static_cast<int>(column % columns_), z = static_cast<int>(column / columns_);
        for (auto const [dx, dz] : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}}) {
            int const nx = x + dx, nz = z + dz;
            if (nx < 0 || nz < 0 || nx >= static_cast<int>(columns_) || nz >= static_cast<int>(rows_)) {
                continue;
            }
            auto const adjacent = grid.column(static_cast<unsigned>(nx), static_cast<unsigned>(nz));
            for (auto next = column_starts_[adjacent]; next < column_starts_[adjacent + 1U]; ++next) {
                if (parents[next] == no_sample && std::abs(samples_[next].height - height) <= settings_.step_m + floor_tolerance) {
                    parents[next] = id;
                    pending.push(next);
                }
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
