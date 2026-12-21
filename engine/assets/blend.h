#pragma once

#include "engine/assets/model_source.h"

namespace tajs::assets {
// Snapshot locator and actual source locator are separate for cross-volume or
// absolute Blender dependencies. Generated manifests remap those dependencies
// when a managed source is reopened outside its original authoring directory.
using BlendSourceDependency =
    std::function<void(std::filesystem::path const& snapshot, std::filesystem::path const& source, std::span<std::uint8_t const> bytes)>;

using BlendManifest =
    std::function<void(std::filesystem::path const&, std::span<std::uint8_t const> generated, std::span<std::uint8_t const> input)>;

ModelSource load_blend(std::filesystem::path const& path, ModelSourceFile const& observe = {}, bool include_unused_images = false,
                       ModelImportOptions options = {}, BlendSourceDependency const& dependency = {}, BlendManifest const& generated = {});

std::filesystem::path find_blender_executable();
} // namespace tajs::assets
