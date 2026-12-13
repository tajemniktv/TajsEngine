// Optional offline generator. No vendor headers or symbols enter the engine or test executable.
#define TINYBVH_NO_SIMD
#define NO_THREADED_BUILDS
#define NO_VOXEL_SUPPORT
#define TINYBVH_IMPLEMENTATION
#include "tiny_bvh.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>

using Clock = std::chrono::steady_clock;
using Point = tinybvh::bvhvec4;

int main() {
    std::ifstream input("ball.raw", std::ios::binary);
    unsigned      count = 0;
    input.read(reinterpret_cast<char*>(&count), 4);
    if (count != 75592)
        return 1;
    std::vector<Point> vertices(3U * count);
    static_assert(sizeof(Point) == 16);
    if (!input.read(reinterpret_cast<char*>(vertices.data()), vertices.size() * sizeof(Point)))
        return 2;
    auto lo = vertices[0], hi = lo;
    for (auto v : vertices) {
        for (unsigned i = 0; i < 3; ++i) {
            lo[i] = std::min(lo[i], v[i]);
            hi[i] = std::max(hi[i], v[i]);
        }
    }
    auto const scale = 2.F / std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    for (auto& v : vertices) {
        for (unsigned i = 0; i < 3; ++i)
            v[i] = (v[i] - (lo[i] + hi[i]) * .5F) * scale;
    }
    std::ofstream out("ball.cwbvh", std::ios::binary);
    auto          write = [&](void const* bytes, std::size_t n) { out.write(static_cast<char const*>(bytes), n); };
    write("TC81", 4);
    write(&count, 4);
    write(&scale, 4);
    write(vertices.data(), vertices.size() * sizeof(Point));
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) {
            for (auto& v : vertices)
                v.y *= 1.01F;
        }
        tinybvh::BVH8_CWBVH tree;
        tree.settings.binnedBVH = true;
        auto const start = Clock::now();
        tree.Build(vertices.data(), count);
        double const elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        if (tree.usedTriBlocks != count * 3U || !tree.usedBlocks || tree.usedBlocks % 5U)
            return 3;
        if (!pass) {
            unsigned const groups = tree.usedBlocks / 5U;
            write(&groups, 4);
            write(tree.bvh8Data, 80ULL * groups);
            for (unsigned i = 0; i < count; ++i)
                write(&tree.bvh8Tris[i * 3U + 2U].w, 4);
        }
        write(&elapsed, sizeof(double));
        std::cout << (pass ? "TinyBVH y*1.01 rebuild" : "TinyBVH normalized build") << " ms=" << elapsed << '\n';
    }
    return out.good() ? 0 : 4;
}
