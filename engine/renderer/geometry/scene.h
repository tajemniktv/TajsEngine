#pragma once

#include "engine/scene/document.h"

namespace tajs::renderer {

struct Vertex {
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
};

struct InstanceData {
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 scale;
    assets::SurfaceMaterial material;
};

struct SceneInstance {
    scene::Shape shape;
    InstanceData data;
};

struct Scene {
    std::vector<SceneInstance> instances;
    DirectX::XMFLOAT3 direction_to_light{};
    DirectX::XMFLOAT3 min{};
    DirectX::XMFLOAT3 max{};
};

std::vector<Vertex> primitive_vertices(scene::Shape shape);
Scene build_scene(const scene::SceneDocument &document);

} // namespace tajs::renderer
