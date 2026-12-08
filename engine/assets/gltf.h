#pragma once

#include "engine/assets/model_source.h"

namespace tajs::assets {
// Compatibility names for existing glTF callers; native import staging is shared
// by model formats rather than being a renderer or serialized asset type.
using GltfInstance = ModelInstance;
using GltfNode = ModelNode;
using GltfMeshSource = ModelMeshSource;
using GltfMaterialSource = ModelMaterialSource;
using GltfImageSource = ModelImageSource;
using GltfAsset = ModelSource;
using GltfSourceFile = ModelSourceFile;
GltfAsset load_gltf(std::filesystem::path const& path, GltfSourceFile const& observe = {}, bool include_unused_external_images = false,
                    ModelImportOptions options = {});
} // namespace tajs::assets
