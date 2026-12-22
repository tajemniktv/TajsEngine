#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include "engine/assets/animation_asset.h"
#include "engine/assets/image_based_environment.h"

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
enum class ModelFormat { Gltf, Obj, Fbx, Pbrt, Blend };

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
    std::optional<std::size_t> camera{};
    std::optional<std::size_t> light{};
    std::optional<std::size_t> environment{};
    // Local visibility is inherited by visual descendants, but not cameras.
    bool                         visible = true;
    std::optional<std::uint32_t> animation_node{};
    bool                         animation_transform = true;
};

struct ModelCameraSource {
    enum class Projection { Perspective, Orthographic };

    std::string          name, key;
    Projection           projection = Projection::Perspective;
    float                near_distance_m = 0.05F;
    std::optional<float> far_distance_m{};
    std::optional<float> aspect_ratio{};
    float                vertical_fov_radians = 0.9817477F;
    DirectX::XMFLOAT2    orthographic_magnification{1, 1};
    DirectX::XMFLOAT3    medium_absorption{}; // Inverse metres.
    DirectX::XMFLOAT3    medium_scattering{};
    float                medium_anisotropy = 0;
};

struct ModelLightSource {
    enum class Kind { Point, Spot, Directional, Area };

    std::string          name, key;
    Kind                 kind = Kind::Point;
    DirectX::XMFLOAT3    color{1, 1, 1};
    float                intensity = 1; // Candela for local lights; lux for directional lights.
    std::optional<float> range_m{};     // No range means inverse-square attenuation without a cutoff.
    float                inner_cone_radians = 0;
    float                outer_cone_radians = 0.785398163F;
    bool                 shadows = true;
    float                width_m = 1, height_m = 1;
    bool                 ellipse = false;
};

struct ModelEnvironmentSource {
    std::string                                  name, key;
    std::shared_ptr<ImageAsset const>            image;
    float                                        strength = 1;
    DirectX::XMFLOAT4X4                          transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::shared_ptr<ImageBasedEnvironment const> image_based{};
};

struct ModelVariantBinding {
    std::size_t primitive = 0, material = 0;
};

struct ModelMaterialVariant {
    std::string                      name, key;
    std::vector<ModelVariantBinding> bindings;
};

struct CanonicalMesh;
struct ModelMeshSource {
    std::string                          name, key;
    std::vector<std::size_t>             primitives;
    std::vector<ModelMaterialVariant>    variants{};
    std::shared_ptr<CanonicalMesh const> canonical{};
};

struct ModelMetallicRoughnessExpression {
    TextureBinding                    primary;
    std::shared_ptr<ImageAsset const> metallic;
    MetallicRoughnessChannels         channels;
    std::optional<TextureMapping>     metallic_mapping{};
};

void resolve_metallic_roughness(SurfaceMaterial& surface, ModelMetallicRoughnessExpression const& expression);

struct ModelMaterialSource {
    std::string                                     name, key;
    std::shared_ptr<SurfaceMaterial const>          surface;
    std::optional<std::uint32_t>                    source_index{};
    std::optional<ModelMetallicRoughnessExpression> metallic_roughness{};
    std::vector<std::string>                        missing_bindings{};
};

struct ModelImageSource {
    std::shared_ptr<ImageAsset const> image;
    std::string                       name, key;
    TextureColorSpace                 color_space = TextureColorSpace::Automatic;
};

// Importer staging data in engine coordinates. Nodes are in parent-before-child
// order; the first material entries share primitive indices with meshes. Extra
// materials may be referenced by named variants. Source mesh entries collect
// those primitives; unused source entries may be empty.
struct ModelSource {
    std::vector<std::shared_ptr<MeshAsset const>> meshes;
    std::vector<ModelInstance>                    instances;
    std::vector<ModelNode>                        nodes;
    std::vector<ModelMeshSource>                  mesh_sources;
    std::vector<ModelMaterialSource>              material_sources;
    std::vector<ModelImageSource>                 images;
    std::vector<ModelCameraSource>                cameras;
    std::vector<ModelLightSource>                 lights;
    std::vector<ModelEnvironmentSource>           environments;
    std::shared_ptr<AnimationSetAsset>            animation;
    ModelFormat                                   format = ModelFormat::Gltf;
    ModelImportOptions                            import_options{};
    std::vector<std::string>                      diagnostics;
    std::vector<std::filesystem::path>            missing_images{};
};

// File paths are relative to the model document's parent, including dependencies.
using ModelSourceFile = std::function<void(std::filesystem::path const&, std::span<std::uint8_t const>)>;
} // namespace tajs::assets
