#include "engine/renderer/emitters/light_tree.h"
#include "engine/renderer/emitters/lights.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>

namespace {
using namespace tajs::renderer;
using Point = DirectX::XMFLOAT3;

void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void rejects(auto&& operation, char const* message) {
    try {
        operation();
    } catch (std::exception const&) {
        return;
    }
    throw std::runtime_error(message);
}

bool finite(Point const& point) { return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z); }

bool contains(LightTreeNode const& node, Point const& point) {
    return !finite(point) || (point.x >= node.minimum.x && point.x <= node.maximum.x && point.y >= node.minimum.y &&
                              point.y <= node.maximum.y && point.z >= node.minimum.z && point.z <= node.maximum.z);
}

std::vector<std::uint32_t> query(std::span<LightTreeNode const> nodes, Point position, std::size_t* visited = nullptr) {
    LightTreeIterator          iterator(nodes, position);
    std::vector<std::uint32_t> result;
    while (auto const index = iterator.next()) {
        result.push_back(*index);
    }
    require(!iterator.next(), "A completed light query must remain at its end.");
    if (visited) {
        *visited = iterator.visited_nodes();
    }
    std::ranges::sort(result);
    require(std::ranges::adjacent_find(result) == result.end(), "A light must never be returned twice by one hierarchy traversal.");
    return result;
}

std::vector<std::uint32_t> brute_bounds(std::span<LightTreeNode const> nodes, Point position) {
    std::vector<std::uint32_t> result;
    for (auto const& node : nodes) {
        if (node.light_index != invalid_light_index && contains(node, position)) {
            result.push_back(node.light_index);
        }
    }
    std::ranges::sort(result);
    return result;
}

bool affects(AnalyticLight const& light, Point position) {
    if (light.kind == 0U) {
        return true;
    }
    Point const offset{position.x - light.position.x, position.y - light.position.y, position.z - light.position.z};
    float const distance_squared = offset.x * offset.x + offset.y * offset.y + offset.z * offset.z;
    if (distance_squared <= 1e-12F || distance_squared >= light.range * light.range) {
        return false;
    }
    return light.kind != 2U ||
           (offset.x * light.direction.x + offset.y * light.direction.y + offset.z * light.direction.z) / std::sqrt(distance_squared) >
               light.outer_cosine;
}

void check_structure(std::span<AnalyticLight const> lights, std::span<LightTreeNode const> nodes) {
    require(nodes.empty() == lights.empty(), "Only an empty light table may have an empty hierarchy.");
    std::vector<unsigned> references(lights.size());
    for (std::size_t index = 0U; index < nodes.size(); ++index) {
        auto const& node = nodes[index];
        require(finite(node.minimum) && finite(node.maximum) && node.minimum.x <= node.maximum.x && node.minimum.y <= node.maximum.y &&
                    node.minimum.z <= node.maximum.z,
                "Published hierarchy bounds must be finite and ordered, including exceptional lights.");
        require(node.next == invalid_light_index || (node.next > index && node.next < nodes.size()),
                "Escape links must advance, remain in bounds, and never form a cycle.");
        if (node.light_index != invalid_light_index) {
            require(node.light_index < lights.size(), "Every light leaf must retain a valid original table row.");
            ++references[node.light_index];
        } else {
            require(index + 1U < nodes.size(), "Every branch must contain children after it in preorder.");
            auto const end = node.next == invalid_light_index ? nodes.size() : node.next;
            for (auto child = index + 1U; child < end; ++child) {
                require(contains(node, nodes[child].minimum) && contains(node, nodes[child].maximum),
                        "A branch must conservatively enclose every descendant light bound.");
            }
        }
    }
    require(std::ranges::all_of(references, [](unsigned count) { return count == 1U; }),
            "Every analytic light must appear once, with no cap, duplication, or dropped directional.");
}

void empty_and_exceptional_inputs() {
    auto const empty = build_light_tree({});
    require(empty.empty() && query(empty, {}).empty(), "An empty scene must support an empty traversal.");

    constexpr float            infinity = std::numeric_limits<float>::infinity();
    constexpr float            nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float            limit = std::numeric_limits<float>::max();
    std::vector<AnalyticLight> lights{
        {.position = {nan, infinity, -infinity}, .range = -1.F, .kind = 0U},
        {.position = {1.F, 2.F, 3.F}, .range = 0.F, .kind = 1U},
        {.position = {1.F, 2.F, 3.F}, .range = -4.F, .kind = 2U},
        {.position = {nan, 0.F, 0.F}, .range = 3.F, .kind = 1U},
        {.range = infinity, .kind = 1U},
        {.range = nan, .kind = 2U},
        {.position = {limit, 0.F, 0.F}, .range = 1.F, .kind = 1U},
        {.position = {-limit, 0.F, 0.F}, .range = limit, .kind = 2U},
        {.position = {0.F, 0.F, 0.F}, .range = 3.F, .kind = 1U},
    };
    auto const nodes = build_light_tree(lights);
    check_structure(lights, nodes);
    auto const                 outside = query(nodes, {1000.F, 1000.F, 1000.F});
    std::vector<std::uint32_t> exceptional(8U);
    std::iota(exceptional.begin(), exceptional.end(), 0U);
    require(outside == exceptional, "Directional and exceptional light bounds must remain uncullable instead of disappearing.");
    require(query(nodes, {limit, -limit, limit}) == exceptional,
            "Uncullable leaves must include finite positions at the floating-point limits.");
    for (auto const position : {Point{nan, 0.F, 0.F}, Point{infinity, 0.F, 0.F}}) {
        auto const all = query(nodes, position);
        require(all.size() == lights.size(), "Nonfinite query positions must conservatively retain every light.");
    }

    std::array<LightTreeNode, 1U> malformed{
        LightTreeNode{.minimum = {-1.F, -1.F, -1.F}, .light_index = 0U, .maximum = {1.F, 1.F, 1.F}, .next = 0U}};
    rejects([&] { query(malformed, {}); }, "A malformed escape cycle must fail instead of hanging CPU traversal.");
    malformed[0].next = 2U;
    rejects([&] { query(malformed, {}); }, "An out-of-range escape must not read beyond the hierarchy.");
    malformed[0].next = invalid_light_index;
    malformed[0].light_index = invalid_light_index;
    rejects([&] { query(malformed, {}); }, "A malformed branch without children must be rejected.");
}

void boundary_conservatism() {
    std::array const lights{
        AnalyticLight{.position = {7.F, -4.F, 11.F}, .range = 2.F, .kind = 1U},
        AnalyticLight{.position = {-10.F, 20.F, -30.F},
                      .range = 5.F,
                      .direction = {0.F, 1.F, 0.F},
                      .outer_cosine = .8F,
                      .inner_cosine = .9F,
                      .kind = 2U},
        AnalyticLight{.position = {1e9F, -1e9F, 1e9F}, .range = 100.F, .kind = 1U},
    };
    auto const nodes = build_light_tree(lights);
    check_structure(lights, nodes);
    for (std::uint32_t index = 0U; index < lights.size(); ++index) {
        auto const& light = lights[index];
        for (unsigned dimension = 0U; dimension < 3U; ++dimension) {
            for (float sign : {-1.F, 1.F}) {
                auto   point = light.position;
                float* value = dimension == 0U ? &point.x : dimension == 1U ? &point.y : &point.z;
                *value += sign * light.range;
                require(std::ranges::contains(query(nodes, point), index),
                        "Range-boundary points must survive broad-phase culling despite floating-point rounding.");
                *value = std::nextafter(*value, dimension == 0U ? light.position.x : dimension == 1U ? light.position.y : light.position.z);
                require(std::ranges::contains(query(nodes, point), index), "Points just inside a local-light range must never be culled.");
            }
        }
    }
}

void randomized_queries_match_exhaustive_lighting() {
    std::mt19937                          random(0x74616a73U);
    std::uniform_real_distribution<float> center(-250.F, 250.F), range(1.F, 80.F), sample(-350.F, 350.F);
    std::vector<AnalyticLight>            lights;
    lights.reserve(257U);
    for (std::uint32_t index = 0U; index < 257U; ++index) {
        lights.push_back({.position = {center(random), center(random), center(random)},
                          .range = range(random),
                          .direction = {0.F, 0.F, 1.F},
                          .outer_cosine = .5F,
                          .radiance = {1.F, 2.F, 3.F},
                          .inner_cosine = .8F,
                          .kind = index % 19U == 0U  ? 0U
                                  : index % 3U == 0U ? 2U
                                                     : 1U,
                          .shadows = index % 2U,
                          .shadow_slice = index * 6U,
                          .padding = index});
    }
    auto const original = lights;
    auto const nodes = build_light_tree(lights);
    require(std::ranges::equal(std::as_bytes(std::span(lights)), std::as_bytes(std::span(original))),
            "Building a spatial hierarchy must not reorder or alter light rows and shadow metadata.");
    check_structure(lights, nodes);
    auto const repeated = build_light_tree(lights);
    require(std::ranges::equal(std::as_bytes(std::span(nodes)), std::as_bytes(std::span(repeated))),
            "Equal light publication must produce deterministic hierarchy traversal.");
    for (unsigned attempt = 0U; attempt < 1024U; ++attempt) {
        Point const position{sample(random), sample(random), sample(random)};
        auto const  candidates = query(nodes, position);
        require(candidates == brute_bounds(nodes, position), "Hierarchy traversal must exactly match an exhaustive bounds query.");
        std::vector<std::uint32_t> expected, actual;
        for (std::uint32_t index = 0U; index < lights.size(); ++index) {
            if (affects(lights[index], position)) {
                expected.push_back(index);
            }
        }
        for (auto const index : candidates) {
            if (affects(lights[index], position)) {
                actual.push_back(index);
            }
        }
        require(actual == expected, "Spatial culling must preserve the full point, spot, and directional lighting result.");
    }
}

void many_lights_and_coincident_centers() {
    constexpr std::uint32_t    count = 70'000U;
    std::vector<AnalyticLight> lights;
    lights.reserve(count + 2U);
    for (std::uint32_t index = 0U; index < count; ++index) {
        lights.push_back({.position = {static_cast<float>(index % 256U) * 32.F, 0.F, static_cast<float>(index / 256U) * 32.F},
                          .range = 2.F,
                          .kind = 1U,
                          .shadow_slice = index});
    }
    lights.insert(lights.begin() + 31U, AnalyticLight{.kind = 0U});
    lights.insert(lights.begin() + 40'001U, AnalyticLight{.kind = 0U});
    auto const nodes = build_light_tree(lights);
    require(query(nodes, {std::numeric_limits<float>::quiet_NaN(), 0.F, 0.F}).size() == lights.size(),
            "Every row in a large light table must be retained in the spatial hierarchy.");
    auto const& last = lights.back();
    std::size_t visited = 0U;
    auto const  result = query(nodes, {last.position.x + .5F, .2F, last.position.z + .1F}, &visited);
    require(result == std::vector<std::uint32_t>{31U, 40'001U, count + 1U},
            "A large scene must retain late light rows and every directional without a scene-light cap.");
    require(visited < 128U && nodes.size() > count,
            "A sparse large-scene query must skip distant subtrees instead of visiting every local light.");
    std::cout << "Sparse query: " << visited << " nodes visited for " << lights.size() << " lights.\n";

    lights.assign(4096U, AnalyticLight{.position = {0.F, 0.F, 0.F}, .range = 2.F, .kind = 2U});
    auto const coincident = build_light_tree(lights);
    auto const all = query(coincident, {.1F, .2F, .3F}, &visited);
    require(all.size() == lights.size() && visited == coincident.size(),
            "Coincident bounds must retain all lights and terminate without recursion or traversal-stack limits.");
    require(query(coincident, {10.F, 0.F, 0.F}, &visited).empty() && visited == 1U,
            "A disjoint query should skip a complete coincident-light subtree at its root.");
}
} // namespace

int main() {
    try {
        empty_and_exceptional_inputs();
        boundary_conservatism();
        randomized_queries_match_exhaustive_lighting();
        many_lights_and_coincident_centers();
        std::cout << "Light hierarchy layout, conservative bounds, exhaustive query equivalence, and original row identities passed.\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
