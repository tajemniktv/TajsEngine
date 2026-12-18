#include "engine/scene/geometry_fixture.h"

#include "engine/assets/primitive_mesh.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tajs::scene {
namespace {
// A continuous height field spanning several frusta. Its analytic gradients
// provide a normal and tangent control independent of the mesh simplifier.
std::shared_ptr<assets::MeshAsset const> relief(bool split) {
    constexpr unsigned side = 128;
    auto               mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-8, -4, -.08F};
    mesh->max = {8, 4, .08F};
    for (unsigned y = 0; y <= side; ++y) {
        for (unsigned x = 0; x <= side; ++x) {
            float const u = float(x) / side, v = float(y) / side;
            float const z = .08F * std::sin(12 * u) * std::cos(16 * v);
            float const dx = .06F * std::cos(12 * u) * std::cos(16 * v);
            float const dy = -.16F * std::sin(12 * u) * std::sin(16 * v);
            float const n = 1.F / std::sqrt(1 + dx * dx + dy * dy);
            float const t = 1.F / std::sqrt(1 + dx * dx);
            mesh->vertices.push_back(
                {.position = {16 * u - 8, 8 * v - 4, z}, .normal = {dx * n, dy * n, -n}, .uv = {u, v}, .tangent = {t, 0, dx * t, -1}});
            if (x < side && y < side) {
                unsigned const i = y * (side + 1) + x;
                mesh->indices.insert(mesh->indices.end(), {i, i + side + 1, i + 1, i + 1, i + side + 1, i + side + 2});
            }
        }
    }
    if (split) {
        // Duplicate the central column so no primitive interpolates across
        // the jump from U=.5 to U=1. The right chart reverses its U axis.
        constexpr unsigned stride = side + 1;
        unsigned const     base = static_cast<unsigned>(mesh->vertices.size());
        for (unsigned y = 0; y <= side; ++y) {
            auto center = mesh->vertices[y * stride + side / 2];
            mesh->vertices.push_back(center);
            for (unsigned x = side / 2; x <= side; ++x) {
                auto& v = mesh->vertices[x == side / 2 ? base + y : y * stride + x];
                v.uv.x = 1.5F - v.uv.x;
                v.tangent = {-v.tangent.x, 0, -v.tangent.z, 1};
            }
            if (y < side) {
                auto* cell = mesh->indices.data() + 6 * (y * side + side / 2);
                cell[0] = base + y;
                cell[1] = cell[4] = base + y + 1;
            }
        }
    }
    return mesh;
}
// Shared geometry with alternating linear opacity ramps. Only the front
// material applies a cutoff, so every discarded sample must expose the rear.
std::shared_ptr<assets::MeshAsset const> striped_sheet(bool vertex_alpha) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-1, -1, 0};
    mesh->max = {1, 1, 0};
    for (unsigned x = 0; x <= 4; ++x) {
        float const u = float(x) / 4.F;
        for (float v : {0.F, 1.F})
            mesh->vertices.push_back({.position = {2 * u - 1, 2 * v - 1, 0},
                                      .normal = {0, 0, -1},
                                      .uv = {u, v},
                                      .tangent = {1, 0, 0, -1},
                                      .color = {1, 1, 1, vertex_alpha ? float(x % 2) : 1.F}});
        if (x != 4) {
            unsigned const i = 2 * x;
            mesh->indices.insert(mesh->indices.end(), {i, i + 1, i + 2, i + 2, i + 1, i + 3});
        }
    }
    return mesh;
}

// A rigid joint translates the sheet. A morph displaces just its top
// edge, giving an exactly linear motion field at every raster sample.
assets::MeshAsset bind_sheet(std::string_view name) {
    auto source = *striped_sheet(false);
    source.source_mesh_name = name;
    if (name == "geo-skin" || name == "geo-deform") {
        source.skin_vertices.assign(source.vertices.size(), {0, 1});
        source.skin_influences = {{0, 1.F}};
    }
    if (name == "geo-morph" || name == "geo-deform") {
        auto& target = source.morph_targets.emplace_back();
        target.name = "Shear";
        for (auto const& vertex : source.vertices)
            target.positions.push_back({.5F * vertex.uv.y, 0, 0});
    }
    assets::validate_mesh_deformation(source);
    return source;
}

std::shared_ptr<assets::MeshAsset const> posed_sheet(std::string_view name, float amplitude,
                                                     std::shared_ptr<assets::MeshAsset const> const& previous) {
    if (name == "geo-rigid")
        return std::make_shared<assets::MeshAsset const>(bind_sheet(name));
    static auto const   skin = std::make_shared<assets::MeshAsset const>(bind_sheet("geo-skin"));
    static auto const   morph = std::make_shared<assets::MeshAsset const>(bind_sheet("geo-morph"));
    static auto const   combined = std::make_shared<assets::MeshAsset const>(bind_sheet("geo-deform"));
    auto const&         bind = name == "geo-morph" ? morph : name == "geo-skin" ? skin : combined;
    DirectX::XMFLOAT4X4 joint;
    DirectX::XMStoreFloat4x4(&joint, DirectX::XMMatrixTranslation(.25F * amplitude, 0, 0));
    auto const weights = std::span(&amplitude, bind->morph_targets.size());
    auto const palette = std::span(&joint, bind->skin_vertices.empty() ? 0U : 1U);
    auto       mesh = std::make_shared<assets::MeshAsset>(assets::deform_mesh(*bind, weights, palette, previous.get()));
    assets::record_morph_pose(mesh, bind, weights, palette);
    mesh->previous_pose_source = previous;
    return mesh;
}

// Top-origin BGRA TGA. The asymmetric opaque interval exposes UV flips.
std::shared_ptr<assets::ImageAsset const> coverage_texture() {
    constexpr unsigned side = 32;
    auto               image = std::make_shared<assets::ImageAsset>();
    auto&              bytes = image->encoded;
    bytes.resize(18 + side * side * 4);
    bytes[2] = 2;
    bytes[12] = bytes[14] = side;
    bytes[16] = 32;
    bytes[17] = 0x28;
    for (unsigned i = 0; i < side * side; ++i) {
        unsigned const x = i % side;
        bytes[18 + i * 4 + 3] = x >= 8 && x < 20 ? 255 : 0;
    }
    return image;
}
} // namespace

RenderWorldSnapshot geometry_fixture(std::string_view name, unsigned count) {
    using namespace DirectX;
    if (std::ranges::find(geometry_fixture_names, name) == geometry_fixture_names.end())
        throw std::invalid_argument("Unknown geometry fixture");
    bool const grid = name == "geo-grid";
    bool const corridor = name == "geo-corridor";
    bool const overlap = name == "geo-overlap" || name == "geo-occluded" || name == "geo-partial";
    if (count && !grid && !corridor && !overlap)
        throw std::invalid_argument("Fixed geometry fixture does not accept a count");
    if (!count)
        count = grid ? 1024U : corridor ? 16U : overlap ? 32U : 1U;
    if (count > (corridor ? 32768U : 131072U))
        throw std::invalid_argument("Geometry fixture exceeds 131072 placements");

    RenderWorldSnapshot world;
    world.environment.strength = 0;
    world.camera.position = {0, 0, -2};
    world.camera.vertical_fov_degrees = 50;
    world.sections.reserve(corridor ? count * 4U : count);
    auto const descriptor = std::ranges::find(assets::primitive_descriptors, name.substr(4), &assets::PrimitiveDescriptor::key);
    auto const kind = descriptor == assets::primitive_descriptors.end() ? assets::PrimitiveKind::Box : descriptor->kind;
    bool const deform = animated_geometry_fixture(name);
    bool const sheet = name == "geo-masked" || name == "geo-cutout";
    bool const height_field = name == "geo-relief" || name == "geo-seam";
    auto const mesh = deform         ? posed_sheet(name, 0, {})
                      : height_field ? relief(name == "geo-seam")
                      : sheet        ? striped_sheet(name == "geo-masked")
                                     : assets::primitive_mesh(kind);
    auto const place = [&](XMFLOAT3 center, XMFLOAT3 size) {
        auto& row = world.sections.emplace_back();
        row.id = static_cast<EntityId>(world.sections.size());
        row.mesh = mesh;
        row.authored_outward_normals = !deform && !height_field && !sheet && assets::primitive_descriptor(kind).authored_outward_normals;
        row.casts_shadows = false;
        auto transform = XMMatrixScalingFromVector(XMLoadFloat3(&size)) * XMMatrixTranslationFromVector(XMLoadFloat3(&center));
        // The native plane lies in XZ. Rotate its +Y face toward the camera.
        if (kind == assets::PrimitiveKind::Plane)
            transform = XMMatrixRotationX(-XM_PIDIV2) * transform;
        XMStoreFloat4x4(&row.transform, transform);
        row.bounds = mesh_bounds(*mesh, transform);
        if (world.sections.size() == 1U)
            world.bounds = row.bounds;
        XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&row.bounds.min)));
        XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&row.bounds.max)));
    };
    if (deform) {
        world.camera.projection_kind = CameraProjection::Orthographic;
        world.camera.orthographic_width_m = 4;
        world.camera.orthographic_height_m = 3;
        place({}, {1, 1, 1});
    } else if (sheet) {
        world.camera.projection_kind = CameraProjection::Orthographic;
        world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2.F;
        place({}, {1, 1, 1});
        world.sections.back().material.alpha_cutoff = .5F;
        if (name == "geo-cutout")
            world.sections.back().material.base_color_texture.image = coverage_texture();
        place({0, 0, 1}, {1, 1, 1});
    } else if (grid) {
        // Keep the grid footprint constant as the instance count increases.
        auto const  side = static_cast<unsigned>(std::ceil(std::sqrt(double(count))));
        float const pitch = 1.4F / float(side);
        float const edge = pitch * .8F;
        for (unsigned i = 0; i < count; ++i)
            place({(float(i % side) + .5F) * pitch - .7F, (float(i / side) + .5F) * pitch - .7F, 0}, {edge, edge, edge});
    } else if (corridor) {
        world.camera.far_distance_m = 4.F * float(count) + 8.F;
        for (unsigned i = 0; i < count; ++i) {
            float const z = float(i) * 4.F;
            place({0, -1.6F, z}, {4, .2F, 4});
            place({-2.1F, 0, z}, {.2F, 3, 4});
            place({2.1F, 0, z}, {.2F, 3, 4});
            place({i % 2U ? -1.25F : 1.25F, 0, z + 1}, {1.5F, 3, .25F});
        }
    } else if (overlap) {
        // Orthographic layers leave screen coverage invariant with depth.
        world.camera.projection_kind = CameraProjection::Orthographic;
        world.camera.far_distance_m = float(count) + 4.F;
        // An equal footprint leaves the conservative Hi-Z border open.
        // The wider front layer covers that border in the occluded control.
        for (unsigned i = 0; i < count; ++i) {
            // A covered stack and an exposed stack share one instanced
            // batch. The visible stack stays behind the wall plane.
            if (name == "geo-partial") {
                if (!i)
                    place({-1.F, 0, 0}, {2.F, 4.F, .1F});
                else {
                    bool const hidden = i <= count / 2;
                    place({hidden ? -.5F : .5F, 0, float(i)}, {hidden ? .25F : .8F, .8F, .1F});
                }
                continue;
            }
            float const side = i == 0 && name == "geo-occluded" ? 4.F : 1.F;
            place({0, 0, float(i)}, {side, side, .1F});
        }
    } else if (name == "geo-mirrored") {
        place({-.55F, 0, 0}, {.8F, 1.2F, .5F});
        place({.55F, 0, 0}, {-.8F, 1.2F, .5F});
    } else if (kind == assets::PrimitiveKind::Column) {
        world.camera.position.z = -4;
        place({0, -.5F, 0}, {1, 1, 1});
    } else {
        if (kind == assets::PrimitiveKind::Capsule)
            world.camera.position.z = -3;
        place({}, {1, 1, 1});
    }
    return world;
}

void pose_geometry_fixture(RenderWorldSnapshot& world, unsigned step) {
    if (world.sections.size() != 1 || !world.sections.front().mesh ||
        !animated_geometry_fixture(world.sections.front().mesh->source_mesh_name))
        throw std::invalid_argument("Pose steps require an animated geometry fixture");
    auto&       row = world.sections.front();
    float const phase = float(step % geometry_pose_period) * 4.F / geometry_pose_period;
    float const amplitude = phase < 1.F ? phase : phase < 3.F ? 2.F - phase : phase - 4.F;
    if (row.mesh->source_mesh_name == "geo-rigid")
        row.transform._41 = .25F * amplitude;
    else
        row.mesh = posed_sheet(row.mesh->source_mesh_name, amplitude, row.mesh);
    world.bounds = row.bounds = mesh_bounds(*row.mesh, DirectX::XMLoadFloat4x4(&row.transform));
}
} // namespace tajs::scene
