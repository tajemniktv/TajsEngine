#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace tajs::assets {
enum class ModelFormat { Gltf, Obj, Fbx };

struct ModelImportOptions {
    bool allow_missing_textures = false;
    bool operator==(ModelImportOptions const&) const = default;
};

// Only an absent external image (including a directory used as its filename)
// is recoverable. Invalid models, ambiguous paths, and corrupt images are not.
class MissingTextureDependency : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ModelInstance {
    std::string         name;
    std::size_t         mesh;
    DirectX::XMFLOAT4X4 transform;
};

struct ModelNode {
    std::string                name;
    std::optional<std::size_t> parent;
    std::optional<std::size_t> mesh;
    DirectX::XMFLOAT4X4        transform;
};

struct ModelMeshSource {
    std::string              name, key;
    std::vector<std::size_t> primitives;
};

struct ModelMaterialSource {
    std::string                            name, key;
    std::shared_ptr<SurfaceMaterial const> surface;
};

struct ModelImageSource {
    std::shared_ptr<ImageAsset const> image;
    std::string                       name, key;
};

// Importer staging data in engine coordinates. Nodes are in parent-before-child
// order; mesh/material arrays share primitive indices, and source mesh entries
// collect those primitives. Unused source entries may be empty.
struct ModelSource {
    std::vector<std::shared_ptr<MeshAsset const>> meshes;
    std::vector<ModelInstance>                    instances;
    std::vector<ModelNode>                        nodes;
    std::vector<ModelMeshSource>                  mesh_sources;
    std::vector<ModelMaterialSource>              material_sources;
    std::vector<ModelImageSource>                 images;
    ModelFormat                                   format = ModelFormat::Gltf;
    ModelImportOptions                            import_options{};
    std::vector<std::string>                      diagnostics;
};

// File paths are relative to the model document's parent, including dependencies.
using ModelSourceFile = std::function<void(std::filesystem::path const&, std::span<std::uint8_t const>)>;
} // namespace tajs::assets
