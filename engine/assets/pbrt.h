#pragma once

#include "engine/assets/model_source.h"

namespace tajs::assets {
// Reads PBRT v4 scene authoring into native geometry/material/entity assets.
// PBRT's integrator, sampling, and spectral/volume behavior are not substituted
// for the engine renderer; approximations and unsupported contracts are explicit.
ModelSource load_pbrt(std::filesystem::path const& path, ModelSourceFile const& observe = {}, bool include_unused_images = false,
                      ModelImportOptions options = {});
} // namespace tajs::assets
