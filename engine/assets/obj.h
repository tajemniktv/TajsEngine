#pragma once

#include "engine/assets/model_source.h"

namespace tajs::assets {
// Loads polygonal Wavefront geometry and its material/image dependencies.
// The result uses the same native import, persistence, and reimport path as glTF.
ModelSource load_obj(std::filesystem::path const& path, ModelSourceFile const& observe = {}, bool include_unused_images = false,
                     ModelImportOptions options = {});
} // namespace tajs::assets
