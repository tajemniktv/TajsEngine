#pragma once

#include "engine/assets/model_source.h"

namespace tajs::assets {
// Static FBX geometry, hierarchy, materials, and image dependencies. Animation,
// skinning, and other unsupported source behavior is reported in diagnostics.
ModelSource load_fbx(std::filesystem::path const& path, ModelSourceFile const& observe = {}, bool include_unused_images = false,
                     ModelImportOptions options = {});
} // namespace tajs::assets
