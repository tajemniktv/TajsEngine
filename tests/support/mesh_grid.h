#pragma once

#include "engine/assets/mesh_asset.h"

#include <memory>

namespace tajs::test {
inline std::shared_ptr<assets::MeshAsset const> grid(unsigned n = 32) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-8, -8, 0};
    mesh->max = {8, 8, .25F};
    mesh->texcoord_mask = 3;
    mesh->tangent_texcoord = 1;
    mesh->source_mesh_name = "Two UV grid";
    mesh->source_primitive_index = 7;
    for (unsigned y = 0; y <= n; ++y) {
        for (unsigned x = 0; x <= n; ++x) {
            float const u = float(x) / n;
            float const v = float(y) / n;
            mesh->vertices.push_back({.position = {16 * u - 8, 16 * v - 8, u * (1 - u)},
                                      .normal = {0, 0, -1},
                                      .uv = {u, v},
                                      .tangent = {1, 0, 0, -1},
                                      .uv1 = {u * 2, v * 3},
                                      .color = {u, 1, v, 1}});
            if (x != n && y != n) {
                unsigned const i = y * (n + 1) + x;
                mesh->indices.insert(mesh->indices.end(), {i, i + n + 1, i + 1, i + 1, i + n + 1, i + n + 2});
            }
        }
    }
    return mesh;
}
} // namespace tajs::test
