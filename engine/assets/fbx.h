#pragma once

#include "engine/assets/model_source.h"

namespace tajs::assets {
// FBX geometry, hierarchy, vertex colors, materials, cameras/lights, and image
// dependencies. Skin/morph defaults are evaluated into static geometry; clips,
// procedural shader nodes, and other unsupported behavior are diagnosed.
ModelSource load_fbx(std::filesystem::path const& path, ModelSourceFile const& observe = {}, bool include_unused_images = false,
                     ModelImportOptions options = {});
} // namespace tajs::assets
