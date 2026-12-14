#include "engine/assets/decomposition.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <tuple>

namespace tajs::assets {
namespace {
using namespace DirectX;
using Soup = std::vector<XMFLOAT3>;
constexpr unsigned hull_limit = 32;
constexpr unsigned triangle_limit = 65536;

auto key(XMFLOAT3 p) { return std::tuple{p.x, p.y, p.z}; }

// Join triangles through coincident corners, including UV and normal seams.
// Sorting also makes disconnected component ordering independent of hashes.
std::vector<Soup> islands(std::span<XMFLOAT3 const> points) {
    std::vector<unsigned> order(points.size()), parent(points.size() / 3);
    std::iota(order.begin(), order.end(), 0U);
    std::iota(parent.begin(), parent.end(), 0U);
    std::ranges::sort(order, {}, [&](unsigned i) { return key(points[i]); });
    auto root = [&](unsigned i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    for (size_t i = 1; i < order.size(); ++i) {
        if (key(points[order[i]]) == key(points[order[i - 1]])) {
            auto a = root(order[i] / 3);
            auto b = root(order[i - 1] / 3);
            parent[std::max(a, b)] = std::min(a, b);
        }
    }
    std::vector<Soup>     parts;
    std::vector<unsigned> slots(parent.size(), hull_limit);
    for (unsigned i = 0; i < parent.size(); ++i) {
        auto& slot = slots[root(i)];
        if (slot == hull_limit) {
            if (parts.size() == hull_limit) {
                throw std::invalid_argument("Compound collision exceeds 32 disconnected pieces. Use a simpler collision source.");
            }
            slot = static_cast<unsigned>(parts.size());
            parts.emplace_back();
        }
        auto face = points.subspan(i * 3, 3);
        parts[slot].insert(parts[slot].end(), face.begin(), face.end());
    }
    return parts;
}

// An interior face plane with substantial support on both sides signals
// concavity. Sample a bounded number of faces for dense render meshes.
struct Split {
    XMVECTOR plane;
    float    epsilon;
    float    score;
};
Split split_plane(Soup const& part) {
    auto lo = XMLoadFloat3(part.data()), hi = lo;
    for (auto const& p : part) {
        lo = XMVectorMin(lo, XMLoadFloat3(&p));
        hi = XMVectorMax(hi, XMLoadFloat3(&p));
    }
    auto         extent = XMVectorMax(XMVectorAbs(lo), XMVectorAbs(hi));
    float const  epsilon = 8 * std::numeric_limits<float>::epsilon() * XMVectorGetX(XMVector3Length(extent));
    float const  tolerance = std::max(epsilon, XMVectorGetX(XMVector3Length(hi - lo)) * .015F);
    float        best = 0;
    XMVECTOR     result = XMVectorZero();
    size_t const count = part.size() / 3;
    size_t const samples = std::min(count, size_t{48});
    for (size_t i = 0; i < samples; ++i) {
        auto const* face = part.data() + 3 * (i * count / samples);
        auto const  a = XMLoadFloat3(face);
        auto const  n = XMVector3Cross(XMLoadFloat3(face + 1) - a, XMLoadFloat3(face + 2) - a);
        auto const  area = XMVectorGetX(XMVector3Length(n));
        if (!(area > 0) || !std::isfinite(area)) {
            continue;
        }
        auto const plane = XMPlaneFromPointNormal(a, n / area);
        auto       low = XMVectorZero(), high = low;
        for (auto const& p : part) {
            auto const d = XMPlaneDotCoord(plane, XMLoadFloat3(&p));
            low = XMVectorMin(low, d);
            high = XMVectorMax(high, d);
        }
        float const depth = std::min(-XMVectorGetX(low), XMVectorGetX(high));
        if (depth > tolerance && depth * area > best) {
            result = plane;
            best = depth * area;
        }
    }
    return {result, epsilon, best};
}

// Clip crossing triangles instead of assigning by centroid. This retains
// both ends of a long face without bridging an empty concavity.
std::array<Soup, 2> cut(Soup const& part, Split const& split, bool reversed) {
    std::array<Soup, 2> children;
    for (size_t i = 0; i < part.size(); i += 3) {
        std::array<float, 3> d;
        for (unsigned j = 0; j < 3; ++j) {
            // Keep transformed coplanar faces on one side despite dot-product rounding.
            float const distance = XMVectorGetX(XMPlaneDotCoord(split.plane, XMLoadFloat3(&part[i + j])));
            d[j] = std::abs(distance) <= split.epsilon ? 0.F : distance;
        }
        auto const [lo, hi] = std::ranges::minmax(d);
        if (lo >= 0 || hi <= 0) {
            // A coplanar exterior face belongs to its solid side.
            auto& target = children[lo == hi && lo == 0 ? reversed : hi > 0];
            target.insert(target.end(), part.data() + i, part.data() + i + 3);
            continue;
        }
        for (unsigned side = 0; side < 2; ++side) {
            std::array<XMFLOAT3, 4> polygon;
            unsigned                n = 0;
            for (unsigned j = 0; j < 3; ++j) {
                auto k = (j + 1) % 3;
                if (side ? d[j] >= 0 : d[j] <= 0) {
                    polygon[n++] = part[i + j];
                }
                if ((d[j] < 0 && d[k] > 0) || (d[j] > 0 && d[k] < 0)) {
                    XMStoreFloat3(&polygon[n++],
                                  XMVectorLerp(XMLoadFloat3(&part[i + j]), XMLoadFloat3(&part[i + k]), d[j] / (d[j] - d[k])));
                }
            }
            for (unsigned j = 2; j < n; ++j) {
                children[side].insert(children[side].end(), {polygon[0], polygon[j - 1], polygon[j]});
            }
        }
    }
    return children;
}

bool inward(Soup const& part) {
    auto const origin = XMLoadFloat3(part.data());
    double     volume = 0;
    for (size_t i = 0; i < part.size(); i += 3) {
        auto a = XMLoadFloat3(&part[i]) - origin;
        auto b = XMLoadFloat3(&part[i + 1]) - origin;
        auto c = XMLoadFloat3(&part[i + 2]) - origin;
        volume += XMVectorGetX(XMVector3Dot(a, XMVector3Cross(b, c)));
    }
    return volume < 0;
}
}

std::vector<Soup> decompose(std::span<DirectX::XMFLOAT3 const> triangles) {
    if (triangles.empty() || triangles.size() % 3 || triangles.size() > 3 * triangle_limit ||
        std::ranges::any_of(triangles, [](auto p) { return !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z); })) {
        throw std::invalid_argument("Compound collision needs 1 to 65536 finite triangles.");
    }
    auto parts = islands(triangles);
    struct Candidate {
        Split    split;
        bool     reversed;
        unsigned depth;
    };
    size_t                 remaining = 8 * triangles.size();
    std::vector<Candidate> candidates;
    auto                   assess = [&](Soup const& part, bool reversed, unsigned depth) {
        Split split{XMVectorZero(), 0, 0};
        if (depth < 6 && part.size() <= remaining) {
            remaining -= part.size();
            split = split_plane(part);
        }
        return Candidate{split, reversed, depth};
    };
    for (auto const& part : parts) {
        candidates.push_back(assess(part, inward(part), 0));
    }
    // Spend the next hull on the strongest remaining concavity. A depth-first
    // walk could spend the entire budget before reaching a second island.
    while (parts.size() < hull_limit) {
        auto best = std::ranges::max_element(candidates, {}, [](auto& c) { return c.split.score; });
        if (!(best->split.score > 0)) {
            break;
        }
        auto slot = static_cast<size_t>(best - candidates.begin());
        auto const [split, reversed, depth] = *best;
        auto children = cut(parts[slot], split, reversed);
        if (children[0].empty() || children[1].empty()) {
            best->split.score = 0;
            continue;
        }
        parts[slot] = std::move(children[0]);
        parts.push_back(std::move(children[1]));
        *best = assess(parts[slot], reversed, depth + 1);
        candidates.push_back(assess(parts.back(), reversed, depth + 1));
    }
    for (auto& part : parts) {
        std::ranges::sort(part, {}, key);
        auto duplicates = std::ranges::unique(part, {}, key);
        part.erase(duplicates.begin(), duplicates.end());
    }
    return parts;
}
}
