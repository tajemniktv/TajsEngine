#pragma once
#include "engine/assets/model_source.h"

namespace tajs::assets {
ModelSource load_blend_stream(std::filesystem::path const& path, ModelImportOptions options = {});
} // namespace tajs::assets
