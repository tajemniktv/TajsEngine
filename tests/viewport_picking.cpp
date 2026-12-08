#include "editor/scene_tools.h"

#include "engine/platform/image.h"

#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;

void require(bool const condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::shared_ptr<assets::MeshAsset> triangle(float const z, DirectX::XMFLOAT2 const uv = {0.25F, 0.5F}) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {
        {.position = {-2, -2, z}, .uv = uv, .uv1 = {0.75F, 0.5F}},
        {.position = {0, 2, z}, .uv = uv, .uv1 = {0.75F, 0.5F}},
        {.position = {2, -2, z}, .uv = uv, .uv1 = {0.75F, 0.5F}},
    };
    mesh->indices = {0, 1, 2};
    mesh->min = {-2, -2, z};
    mesh->max = {2, 2, z};
    return mesh;
}

scene::EvaluatedStaticMeshSection section(scene::EntityId const id, float const z) {
    scene::EvaluatedStaticMeshSection result;
    result.id = id;
    result.mesh = triangle(z);
    DirectX::XMStoreFloat4x4(&result.transform, DirectX::XMMatrixIdentity());
    return result;
}

scene::EntityId pick(scene::RenderWorldSnapshot const& world) {
    scene::Camera camera;
    camera.position = {0, 0, -6};
    return editor::pick_object(world, camera, 32, 24, 65, 49);
}

void coverage() {
    scene::RenderWorldSnapshot world;
    world.sections = {section(10, 0), section(20, -1)};
    auto& front = world.sections.back();
    front.material.alpha_blend = true;
    front.material.opacity = 0;
    require(pick(world) == 10, "A fully transparent placement must not intercept viewport selection.");
    front.material.opacity = 0.1F;
    require(pick(world) == 20, "A visible blended surface must remain selectable.");
    front.material.opacity = 0;
    front.material.alpha_blend = false;
    require(pick(world) == 20, "Opacity is inactive for opaque materials without an alpha cutoff.");
    front.material.alpha_cutoff = 0.5F;
    require(pick(world) == 10, "A scalar alpha mask must expose the object behind it.");

    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded = platform::encode_texture_png({.width = 2, .height = 1, .pixels = {255, 255, 255, 0, 255, 255, 255, 255}});
    front.material.opacity = 1;
    front.material.base_color_texture.image = image;
    require(pick(world) == 10, "A base-color texture hole must expose the object behind it.");
    front.material.base_color_texture.texcoord = 1;
    require(pick(world) == 20, "Coverage must use the authored UV set.");
    front.material.base_color_texture.texcoord = 0;
    front.mesh = triangle(-1, {1.25F, 0.5F});
    require(pick(world) == 10, "Repeat addressing must wrap the mask at level zero.");
    front.material.base_color_texture.address_u = assets::TextureAddress::Clamp;
    require(pick(world) == 20, "Clamp addressing must retain the edge texel.");
    front.material.base_color_texture.address_u = assets::TextureAddress::Mirror;
    require(pick(world) == 20, "Mirror addressing must reflect odd UV intervals.");
    front.mesh = triangle(-1, {-0.25F, 0.5F});
    require(pick(world) == 10, "Negative mirrored UVs must sample the reflected first texel.");

    front.mesh = triangle(-1, {0.5F, 0.5F});
    front.material.alpha_cutoff = 0.49F;
    require(pick(world) == 20, "Bilinear coverage above the cutoff must remain selectable.");
    front.material.alpha_cutoff = 0.51F;
    require(pick(world) == 10, "Bilinear coverage below the cutoff must expose the next object.");

    // The nearest triangle can be a hole while a farther triangle in the same
    // section is solid. Rejecting the entire mesh after one hit is incorrect.
    auto       mesh = triangle(-2);
    auto const farther = triangle(-1, {0.75F, 0.5F});
    mesh->vertices.insert(mesh->vertices.end(), farther->vertices.begin(), farther->vertices.end());
    mesh->indices.insert(mesh->indices.end(), {3, 4, 5});
    mesh->max.z = -1;
    front.mesh = mesh;
    front.material.alpha_cutoff = 0.5F;
    require(pick(world) == 20, "Picking must continue through cutout triangles inside one mesh.");
    DirectX::XMStoreFloat4x4(&front.transform, DirectX::XMMatrixScaling(-1.5F, 0.7F, 2.0F));
    require(pick(world) == 20, "Mirrored nonuniform placements must preserve covered-hit selection.");
}

void point_and_line_coverage() {
    scene::RenderWorldSnapshot world;
    auto                       background = section(10, 2);
    auto                       points = std::make_shared<assets::MeshAsset>();
    points->topology = assets::MeshTopology::Points;
    points->vertices = {{.position = {0, 0, 0}}};
    points->indices = {0};
    auto front = section(20, 0);
    front.mesh = points;
    world.sections = {background, front};
    require(pick(world) == 20, "An authored point covers one viewport pixel and must remain selectable without triangle conversion.");
    front.material.alpha_blend = true;
    front.material.opacity = 0;
    world.sections.back() = front;
    require(pick(world) == 10, "A transparent point must not intercept surface selection.");
    auto lines = std::make_shared<assets::MeshAsset>();
    lines->topology = assets::MeshTopology::Lines;
    lines->vertices = {{.position = {-1, 0, 0}}, {.position = {1, 0, 0}}};
    lines->indices = {0, 1};
    front.mesh = lines;
    front.material.opacity = 1;
    world.sections.back() = front;
    require(pick(world) == 20, "Indexed line segments must participate in depth-ordered viewport selection.");
    front.transform._43 = 3;
    world.sections.back() = front;
    require(pick(world) == 10, "A point/line behind an opaque triangle must not override its depth.");
    scene::Camera camera;
    camera.position = {0, 0, -6};
    front.transform._43 = 0;
    world.sections.back() = front;
    require(editor::pick_object(world, camera, 32, 25, 65, 49) == 10,
            "A one-pixel line must not acquire world-space thickness during picking.");
}
} // namespace

int main() {
    try {
        coverage();
        point_and_line_coverage();
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
