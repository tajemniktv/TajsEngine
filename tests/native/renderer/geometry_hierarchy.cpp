#include "engine/assets/mesh_hierarchy_trial.h"
#include "engine/project/native_project.h"
#include "engine/scene/render_world.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <tuple>

namespace tajs::test {
namespace {
using assets::DetailHierarchyCandidate;
using assets::DetailHierarchyTrial;
using assets::GeometryGroup;
using assets::MeshAsset;
using assets::MeshVertex;
using assets::VirtualGeometry;

constexpr unsigned invalid = ~0U;
using IndexList = std::vector<unsigned>;

std::span<unsigned const> corners(VirtualGeometry const& geometry, unsigned id) {
    auto const& group = geometry.groups[id];
    return std::span(geometry.mesh->indices).subspan(group.first_index, group.index_count);
}

std::shared_ptr<MeshAsset> perforated_panel(bool shell) {
    constexpr unsigned width = 64, height = 48;
    auto               mesh = std::make_shared<MeshAsset>();
    auto               panel = [&](unsigned left, unsigned right, bool back) {
        auto const first = static_cast<unsigned>(mesh->vertices.size());
        for (auto y = 0U; y <= height; ++y) {
            for (auto x = left; x <= right; ++x) {
                float const u = float(x) / width, v = float(y) / height;
                float const rise = .11F * std::sin(u * 18.F) * std::cos(v * 16.F) + .21F * u * u;
                MeshVertex  vertex;
                vertex.position = {2.F * u - 1.F, 2.F * v - 1.F, rise - (back ? .045F : 0.F)};
                vertex.uv = {left ? u - .5F : u, v};
                vertex.normal = {0, 0, back ? -1.F : 1.F};
                mesh->vertices.push_back(vertex);
            }
        }
        auto const row = right - left + 1;
        for (auto y = 0U; y < height; ++y) {
            for (auto x = left; x < right; ++x) {
                // Open edges, a diagonal set of perforations and separate coincident UV charts.
                if ((x >= 13 && x < 20 && y >= 16 && y < 28) || (x >= 38 && x < 44 && y >= 9 && y < 20) ||
                    (x >= 44 && x < 50 && y >= 20 && y < 28) || (back && x > 28 && x < 34 && y > 30 && y < 43))
                    continue;
                auto const a = first + y * row + x - left;
                auto const b = a + 1, c = a + row, d = c + 1;
                for (auto index : back ? std::array{a, d, b, a, c, d} : std::array{a, b, d, a, d, c})
                    mesh->indices.push_back(index);
            }
        }
    };
    panel(0, width / 2, false);
    panel(width / 2, width, false);
    if (shell)
        panel(0, width, true);
    mesh->min = {-1, -1, -.2F};
    mesh->max = {1, 1, .4F};
    return mesh;
}

DetailHierarchyCandidate forest_replacements(VirtualGeometry geometry) {
    DetailHierarchyCandidate candidate{.geometry = std::move(geometry), .replacements = {}};
    std::vector<IndexList>   children(candidate.geometry.groups.size());
    for (unsigned id = 0; id < children.size(); ++id) {
        auto const parent = candidate.geometry.groups[id].parent;
        if (parent != invalid)
            children[parent].push_back(id);
    }
    for (unsigned id = 0; id < children.size(); ++id) {
        if (!children[id].empty())
            candidate.replacements.push_back({std::move(children[id]), {id}, candidate.geometry.groups[id].error_m});
    }
    return candidate;
}

// Sum oriented edges. An omitted or doubled patch boundary leaves a nonzero
// balance. Interior diagonal changes cancel and coincident indices stay distinct.
using EdgeBalance = std::map<std::pair<unsigned, unsigned>, int>;
EdgeBalance boundary(VirtualGeometry const& geometry, std::span<unsigned const> groups) {
    EdgeBalance edges;
    for (auto id : groups) {
        auto const indices = corners(geometry, id);
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            for (unsigned j = 0; j < 3; ++j) {
                auto const a = indices[i + j], b = indices[i + (j + 1) % 3];
                if (a != b)
                    edges[std::minmax(a, b)] += a < b ? 1 : -1;
            }
        }
    }
    std::erase_if(edges, [](auto const& entry) { return entry.second == 0; });
    return edges;
}

bool encloses(GeometryGroup const& outer, GeometryGroup const& inner) {
    return outer.min.x <= inner.min.x && outer.min.y <= inner.min.y && outer.min.z <= inner.min.z && outer.max.x >= inner.max.x &&
           outer.max.y >= inner.max.y && outer.max.z >= inner.max.z && outer.error_m >= inner.error_m;
}

void check_replacements(DetailHierarchyCandidate const& candidate, MeshAsset const& source, bool expect_regrouping) {
    auto const& geometry = candidate.geometry;
    auto const  count = geometry.groups.size();
    ASSERT_TRUE(assets::conservative_geometry_groups(geometry.groups));
    ASSERT_EQ(geometry.mesh->indices.size() / 3, geometry.source_triangles.size());
    std::vector<unsigned> producer(count, invalid), consumer(count, invalid);
    for (unsigned i = 0; i < candidate.replacements.size(); ++i) {
        auto const& replacement = candidate.replacements[i];
        ASSERT_FALSE(replacement.finer.empty());
        ASSERT_FALSE(replacement.coarser.empty());
        ASSERT_LT(*std::ranges::max_element(replacement.finer), *std::ranges::min_element(replacement.coarser));
        for (auto id : replacement.finer) {
            ASSERT_LT(id, count);
            ASSERT_EQ(consumer[id], invalid);
            consumer[id] = i;
        }
        for (auto id : replacement.coarser) {
            ASSERT_LT(id, count);
            ASSERT_EQ(producer[id], invalid);
            producer[id] = i;
            auto const& parent = geometry.groups[id];
            EXPECT_EQ(parent.error_m, replacement.error_m);
            for (auto child : replacement.finer)
                EXPECT_TRUE(encloses(parent, geometry.groups[child]));
        }
        EXPECT_TRUE(boundary(geometry, replacement.finer) == boundary(geometry, replacement.coarser)) << "replacement " << i;
    }
    std::vector<unsigned> exact_uses(source.indices.size() / 3);
    bool                  regrouped = false;
    for (auto const& replacement : candidate.replacements) {
        std::set<unsigned> consumers;
        for (auto id : replacement.coarser) {
            if (consumer[id] != invalid)
                consumers.insert(consumer[id]);
        }
        regrouped |= consumers.size() > 1;
    }
    if (expect_regrouping)
        EXPECT_TRUE(regrouped);
    for (unsigned id = 0; id < count; ++id) {
        auto const& group = geometry.groups[id];
        auto const  indices = corners(geometry, id);
        for (auto index : indices) {
            ASSERT_LT(index, source.vertices.size());
            auto const& p = source.vertices[index].position;
            EXPECT_TRUE(encloses(group, GeometryGroup{p, p}));
        }
        for (unsigned i = 0; i < group.index_count; i += 3) {
            auto const face = geometry.source_triangles[(group.first_index + i) / 3];
            if (producer[id] != invalid) {
                EXPECT_EQ(face, invalid);
                continue;
            }
            ASSERT_LT(face, exact_uses.size());
            ++exact_uses[face];
            EXPECT_TRUE(std::ranges::equal(indices.subspan(i, 3), std::span(source.indices).subspan(face * 3, 3)));
        }
    }
    EXPECT_TRUE(std::ranges::all_of(exact_uses, [](unsigned count) { return count == 1; }));
}

IndexList select_cut(DetailHierarchyCandidate const& candidate, float error_m, std::optional<unsigned> missing = std::nullopt) {
    std::vector<unsigned char> live(candidate.geometry.groups.size(), 1);
    for (auto const& replacement : candidate.replacements)
        for (auto id : replacement.finer)
            live[id] = 0;
    for (auto const& replacement : candidate.replacements | std::views::reverse) {
        if (replacement.error_m <= error_m)
            continue;
        auto const available = [&](unsigned id) { return missing != id; };
        auto const selected = [&](unsigned id) { return live[id] != 0; };
        if (!std::ranges::all_of(replacement.finer, available) || !std::ranges::all_of(replacement.coarser, selected))
            continue;
        for (auto id : replacement.coarser)
            live[id] = 0;
        for (auto id : replacement.finer)
            live[id] = 1;
    }
    IndexList cut;
    for (unsigned id = 0; id < live.size(); ++id) {
        if (live[id])
            cut.push_back(id);
    }
    return cut;
}

IndexList cut_indices(VirtualGeometry const& geometry, std::span<unsigned const> cut) {
    IndexList indices;
    for (auto id : cut) {
        auto const stream = corners(geometry, id);
        indices.insert(indices.end(), stream.begin(), stream.end());
    }
    return indices;
}

constexpr unsigned resolution = 112;
struct View {
    std::array<float, 3> right, up, forward;
};
constexpr std::array views{View{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, View{{.6F, 0, -.8F}, {0, 1, 0}, {.8F, 0, .6F}},
                           View{{-1, 0, 0}, {0, .8F, .6F}, {0, .6F, -.8F}}};

struct Sample {
    float    depth = std::numeric_limits<float>::infinity();
    unsigned hits = 0;
};

struct ProjectionVolume {
    DirectX::XMFLOAT3 center{};
    float             diameter_m = 2.8F;
};

std::vector<Sample> sample_projection(MeshAsset const& source, std::span<unsigned const> indices, View const& view,
                                      ProjectionVolume volume) {
    auto dot = [](DirectX::XMFLOAT3 p, auto const& axis) { return p.x * axis[0] + p.y * axis[1] + p.z * axis[2]; };
    std::vector<DirectX::XMFLOAT3> projected;
    projected.reserve(source.vertices.size());
    float const scale = resolution / volume.diameter_m;
    for (auto const& vertex : source.vertices) {
        auto const p = DirectX::XMFLOAT3{vertex.position.x - volume.center.x, vertex.position.y - volume.center.y,
                                         vertex.position.z - volume.center.z};
        projected.push_back(
            {dot(p, view.right) * scale + resolution / 2.F, dot(p, view.up) * scale + resolution / 2.F, dot(p, view.forward)});
    }
    auto                edge = [](auto a, auto b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
    std::vector<Sample> samples(resolution * resolution);
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        auto const [a, b, c] = std::array{projected[indices[i]], projected[indices[i + 1]], projected[indices[i + 2]]};
        auto const area = edge(a, b, c.x, c.y);
        if (area == 0.)
            continue;
        auto const min_x = std::clamp(int(std::floor(std::min({a.x, b.x, c.x}))), 0, int(resolution));
        auto const max_x = std::clamp(int(std::ceil(std::max({a.x, b.x, c.x}))), 0, int(resolution));
        auto const min_y = std::clamp(int(std::floor(std::min({a.y, b.y, c.y}))), 0, int(resolution));
        auto const max_y = std::clamp(int(std::ceil(std::max({a.y, b.y, c.y}))), 0, int(resolution));
        for (int y = min_y; y < max_y; ++y) {
            for (int x = min_x; x < max_x; ++x) {
                // Noncentral sample offsets avoid exact ties on the regular grid.
                double const u = edge(b, c, x + .371, y + .613) / area;
                double const v = edge(c, a, x + .371, y + .613) / area;
                double const w = 1. - u - v;
                if (std::min({u, v, w}) < 0.)
                    continue;
                auto& sample = samples[y * resolution + x];
                ++sample.hits;
                sample.depth = std::min(sample.depth, static_cast<float>(u * a.z + v * b.z + w * c.z));
            }
        }
    }
    return samples;
}

struct Quality {
    double   coverage = 0., depth_rms_m = 0.;
    unsigned missing = 0, extra = 0, changed_hits = 0;
};

Quality measure(MeshAsset const& source, std::span<unsigned const> indices, std::span<std::vector<Sample> const> reference,
                ProjectionVolume volume) {
    Quality quality;
    for (std::size_t view = 0; view < views.size(); ++view) {
        auto const samples = sample_projection(source, indices, views[view], volume);
        double     squared = 0.;
        unsigned   matched = 0, surface = 0, missing = 0, extra = 0;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            auto const actual = samples[i], exact = reference[view][i];
            surface += exact.hits != 0;
            missing += exact.hits && !actual.hits;
            extra += actual.hits && !exact.hits;
            quality.changed_hits += exact.hits != actual.hits;
            if (exact.hits && actual.hits) {
                double const delta = actual.depth - exact.depth;
                squared += delta * delta;
                ++matched;
            }
        }
        quality.coverage = std::max(quality.coverage, double(missing + extra) / std::max(1U, surface));
        if (surface || extra) {
            quality.depth_rms_m =
                std::max(quality.depth_rms_m, matched ? std::sqrt(squared / matched) : std::numeric_limits<double>::infinity());
        }
        quality.missing += missing;
        quality.extra += extra;
    }
    return quality;
}

struct CutMeasurement {
    std::size_t bytes;
    unsigned    triangles;
    Quality     quality;
};

std::size_t metadata_bytes(DetailHierarchyCandidate const& candidate, bool dag) {
    auto bytes = candidate.geometry.groups.size() * sizeof(GeometryGroup);
    if (dag) {
        for (auto const& op : candidate.replacements)
            bytes += (4 + op.finer.size() + op.coarser.size()) * sizeof(unsigned) + sizeof(float);
    }
    return bytes;
}

std::vector<CutMeasurement> measure_policy(DetailHierarchyCandidate const& candidate, MeshAsset const& mesh,
                                           std::span<std::vector<Sample> const> reference, ProjectionVolume volume, bool dag, bool spatial,
                                           std::size_t trial_limit) {
    auto const&        geometry = candidate.geometry;
    std::vector<float> thresholds{0.F};
    for (auto const& op : candidate.replacements)
        thresholds.push_back(op.error_m);
    std::ranges::sort(thresholds);
    auto const tail = std::ranges::unique(thresholds);
    thresholds.erase(tail.begin(), tail.end());
    // Imported assets and regression checks bound the sampled quantiles while
    // always keeping both endpoints (exact full cut and coarsest cut).
    if (trial_limit > 1 && thresholds.size() > trial_limit) {
        std::vector<float> bounded;
        for (std::size_t i = 0; i < trial_limit; ++i)
            bounded.push_back(thresholds[i * (thresholds.size() - 1) / (trial_limit - 1)]);
        thresholds = std::move(bounded);
    }
    std::set<IndexList>         visited;
    std::vector<CutMeasurement> measurements;
    auto const                  metadata = metadata_bytes(candidate, dag);
    auto const                  exact_cut = select_cut(candidate, 0.F);
    auto const                  exact_boundary = boundary(geometry, exact_cut);
    for (auto threshold : thresholds) {
        auto const cut = select_cut(candidate, threshold);
        if (spatial)
            EXPECT_EQ(cut, assets::select_geometry_cut(geometry, {0, 0, 0, 1}, 1.F, threshold));
        if (!visited.insert(cut).second)
            continue;
        EXPECT_TRUE(boundary(geometry, cut) == exact_boundary);
        auto const               indices = cut_indices(geometry, cut);
        std::set<unsigned> const vertices(indices.begin(), indices.end());
        auto const               triangles = static_cast<unsigned>(indices.size() / 3);
        // Charge common uncompressed streams and complete hierarchy metadata.
        // Vertices are shared across the cut, with one correspondence word per triangle.
        auto const bytes = metadata + vertices.size() * sizeof(MeshVertex) + (indices.size() + triangles) * sizeof(unsigned);
        measurements.push_back({bytes, triangles, measure(mesh, indices, reference, volume)});
    }
    return measurements;
}

void print_comparison(std::string_view fixture, std::string_view topology, std::size_t metadata, std::size_t cooked_bytes, double cook_ms,
                      std::span<CutMeasurement const> measurements, std::size_t source_bytes) {
    std::string result = std::format("{} {} cook_ms={:.2f} shared_leaves={} metadata_B={} cooked_B={} cuts={}\n", fixture, topology,
                                     cook_ms, topology != "spatial-forest", metadata, cooked_bytes, measurements.size());
    for (auto percent : {35U, 55U, 75U, 100U, 125U}) {
        auto const limit = source_bytes * percent / 100;
        auto const best = std::ranges::min_element(measurements, {}, [=](CutMeasurement const& sample) {
            bool const fits = sample.bytes <= limit;
            return std::tuple{!fits, sample.quality.coverage, sample.quality.depth_rms_m, sample.bytes};
        });
        if (best->bytes <= limit)
            result += std::format("  cap_B={} used_B={} triangles={} coverage_pct={:.4f} depth_rms_m={:.6f} missing={} extra={}\n", limit,
                                  best->bytes, best->triangles, 100. * best->quality.coverage, best->quality.depth_rms_m,
                                  best->quality.missing, best->quality.extra);
        else
            result += std::format("  cap_B={} unavailable\n", limit);
    }
    for (auto const [coverage, depth] : {std::pair{.005, .005}, std::pair{.01, .01}, std::pair{.02, .02}}) {
        auto const matches = [=](CutMeasurement const& sample) {
            return sample.quality.coverage <= coverage && sample.quality.depth_rms_m <= depth;
        };
        auto const best = std::ranges::min_element(measurements, {},
                                                   [&](CutMeasurement const& sample) { return std::pair{!matches(sample), sample.bytes}; });
        if (matches(*best))
            result += std::format("  quality_cap_pct={:.2f} quality_depth_rms_m={:.3f} min_B={} triangles={}\n", coverage * 100., depth,
                                  best->bytes, best->triangles);
        else
            result += std::format("  quality_cap_pct={:.2f} quality_depth_rms_m={:.3f} unavailable\n", coverage * 100., depth);
    }
    std::fputs(result.c_str(), stdout);
}
void compare_hierarchies(std::string_view name, std::shared_ptr<MeshAsset const> const& source, ProjectionVolume volume, bool synthetic,
                         bool report_budgets) {
    using Clock = std::chrono::steady_clock;
    SCOPED_TRACE(name);
    std::array<std::vector<Sample>, views.size()> reference;
    for (std::size_t i = 0; i < views.size(); ++i)
        reference[i] = sample_projection(*source, source->indices, views[i], volume);
    ASSERT_TRUE(std::ranges::any_of(
        reference, [](auto const& view) { return std::ranges::any_of(view, [](Sample const& sample) { return sample.hits != 0; }); }));
    if (synthetic) {
        // Negative controls for missed and doubled surface samples.
        auto const dropped = measure(*source, std::span(source->indices).subspan(source->indices.size() / 6 * 3), reference, volume);
        EXPECT_GT(dropped.missing, 0U);
        IndexList doubled(source->indices.begin(), source->indices.end());
        doubled.insert(doubled.end(), source->indices.begin(), source->indices.end());
        auto const overdraw = measure(*source, doubled, reference, volume);
        EXPECT_EQ(overdraw.missing + overdraw.extra, 0U);
        EXPECT_GT(overdraw.changed_hits, 0U);
    }
    auto const        start = Clock::now();
    auto const        baseline = forest_replacements(assets::cook_virtual_geometry(source));
    auto const        baseline_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    auto const        source_bytes = assets::mesh_geometry_bytes(*source) + source->indices.size() / 3 * sizeof(unsigned);
    std::size_t const trial_limit = !report_budgets ? 3 : (synthetic ? 0 : 32);
    for (unsigned alternative = 0; alternative < 3; ++alternative) {
        bool const spatial = alternative == 0, dag = alternative == 2;
        auto const topology = spatial ? "spatial-forest" : dag ? "group-dag" : "adjacency-forest";
        SCOPED_TRACE(topology);
        auto const  started_trial = Clock::now();
        auto const  trial = spatial ? DetailHierarchyCandidate{}
                                    : assets::cook_detail_hierarchy_trial(baseline.geometry, dag ? DetailHierarchyTrial::GroupDag
                                                                                                 : DetailHierarchyTrial::AdjacencyForest);
        auto const& candidate = spatial ? baseline : trial;
        auto const  trial_ms = std::chrono::duration<double, std::milli>(Clock::now() - started_trial).count();
        ASSERT_TRUE(candidate.geometry.mesh);
        ASSERT_NO_FATAL_FAILURE(check_replacements(candidate, *source, synthetic && dag));
        auto const measurements = measure_policy(candidate, *source, reference, volume, dag, spatial, trial_limit);
        ASSERT_FALSE(measurements.empty());
        EXPECT_EQ(measurements.front().quality.changed_hits, 0U);
        EXPECT_DOUBLE_EQ(measurements.front().quality.depth_rms_m, 0.);
        EXPECT_EQ(measurements.front().triangles, source->indices.size() / 3);
        if (synthetic) {
            ASSERT_GT(measurements.size(), 1U);
            EXPECT_LT(measurements.back().triangles, measurements.front().triangles);
            EXPECT_LT(measurements.back().bytes, measurements.front().bytes);
        }
        if (!candidate.replacements.empty()) {
            auto const missing = select_cut(candidate, 0.F, candidate.replacements.front().finer.front());
            for (auto sibling : candidate.replacements.front().finer)
                EXPECT_FALSE(std::ranges::contains(missing, sibling));
            EXPECT_TRUE(boundary(candidate.geometry, missing) == boundary(candidate.geometry, select_cut(candidate, 0.F)));
        }
        if (report_budgets) {
            auto const metadata = metadata_bytes(candidate, dag);
            auto const cooked_bytes = metadata + assets::mesh_geometry_bytes(*candidate.geometry.mesh) +
                                      candidate.geometry.source_triangles.size() * sizeof(unsigned);
            print_comparison(name, topology, metadata, cooked_bytes, spatial ? baseline_ms : trial_ms, measurements, source_bytes);
        }
    }
}
} // namespace

TEST(RendererGeometryHierarchyCpu, ComparesDetailHierarchiesAtCommonBudgets) {
    ASSERT_NO_FATAL_FAILURE(compare_hierarchies("perforated-panel", perforated_panel(false), {}, true, false));
    ASSERT_NO_FATAL_FAILURE(compare_hierarchies("thin-shell", perforated_panel(true), {}, true, false));
}

TEST(RendererGeometryHierarchyCpu, DetailHierarchyBudgetComparison) {
    ASSERT_NO_FATAL_FAILURE(compare_hierarchies("perforated-panel", perforated_panel(false), {}, true, true));
    ASSERT_NO_FATAL_FAILURE(compare_hierarchies("thin-shell", perforated_panel(true), {}, true, true));
}

TEST(RendererGeometryHierarchyCpu, KeepsIndexedBoundariesAtSplitWedges) {
    constexpr unsigned size = 20;
    auto               source = std::make_shared<MeshAsset>();
    for (unsigned y = 0; y <= size; ++y) {
        for (unsigned x = 0; x <= size; ++x)
            source->vertices.push_back({.position = {float(x), float(y), 0.F}, .normal = {0, 0, 1}});
    }

    // Give some corners a different UV without moving their point. Partial
    // fans around these points can simplify while using the wrong wedge.
    IndexList wedges(source->vertices.size(), invalid);
    unsigned  split_pattern = 1;
    for (unsigned y = 0; y < size; ++y) {
        for (unsigned x = 0; x < size; ++x) {
            auto const a = y * (size + 1) + x, b = a + 1, c = a + size + 1, d = c + 1;
            for (auto vertex : {a, b, d, a, d, c}) {
                split_pattern = 1664525U * split_pattern + 1013904223U;
                if (vertex % 7 == 0 && (split_pattern >> 24) % 4 == 0) {
                    if (wedges[vertex] == invalid) {
                        wedges[vertex] = static_cast<unsigned>(source->vertices.size());
                        auto wedge = source->vertices[vertex];
                        wedge.uv.x = 1.F;
                        source->vertices.push_back(wedge);
                    }
                    vertex = wedges[vertex];
                }
                source->indices.push_back(vertex);
            }
        }
    }
    source->max = {float(size), float(size), 0};
    auto const baseline = forest_replacements(assets::cook_virtual_geometry(source));
    ASSERT_FALSE(baseline.replacements.empty());
    ASSERT_NO_FATAL_FAILURE(check_replacements(baseline, *source, false));
}

TEST(RendererGeometryHierarchyCpu, DISABLED_LabHierarchy) {
    wchar_t*    raw = nullptr;
    std::size_t length = 0;
    ASSERT_EQ(_wdupenv_s(&raw, &length, L"TAJS_DEMAND_SCENE"), 0);
    std::unique_ptr<wchar_t, decltype(&std::free)> path(raw, std::free);
    ASSERT_TRUE(path);
    auto const                                            opened = scene::open_scene(path.get());
    auto const                                            world = scene::extract_render_world(opened.document, opened.assets);
    std::set<MeshAsset const*>                            seen;
    std::vector<scene::EvaluatedStaticMeshSection const*> candidates;
    for (auto const& section : world.sections) {
        auto const& mesh = section.mesh;
        auto const& mat = section.material;
        if (!mesh || !assets::static_mesh_candidate(*mesh) || mat.opacity < 1.F || mat.alpha_blend || mat.alpha_cutoff > 0.F ||
            mat.transmission > 0.F || mat.diffuse_transmission > 0.F || mat.hair || mat.null_interface || section.displaced ||
            mesh->indices.size() < 3'000 || mesh->indices.size() > 150'000 || !seen.insert(mesh.get()).second)
            continue;
        candidates.push_back(&section);
    }
    ASSERT_FALSE(candidates.empty()) << "No eligible static opaque sections within 1,000 to 50,000 triangles.";
    std::ranges::stable_sort(candidates, {}, [](auto section) { return section->mesh->indices.size(); });
    std::set<std::size_t> const samples{candidates.size() / 4, candidates.size() / 2, candidates.size() - 1};
    std::printf("Lab hierarchy: %zu eligible opaque sections, %zu sampled at up to 32 thresholds per candidate\n", candidates.size(),
                samples.size());
    for (auto index : samples) {
        auto const& section = *candidates[index];
        auto const& mesh = section.mesh;
        auto const [lo, hi] = std::pair{mesh->min, mesh->max};
        auto const diameter = std::hypot(hi.x - lo.x, hi.y - lo.y, hi.z - lo.z);
        ASSERT_GT(diameter, 0.F);
        ProjectionVolume const volume{{(lo.x + hi.x) * .5F, (lo.y + hi.y) * .5F, (lo.z + hi.z) * .5F}, diameter * 1.15F};
        auto const name = std::format("lab-section[{}] {}#{}, {} triangles", index, mesh->source_mesh_name, mesh->source_primitive_index,
                                      mesh->indices.size() / 3);
        ASSERT_NO_FATAL_FAILURE(compare_hierarchies(name, mesh, volume, false, true));
    }
}
} // namespace tajs::test
