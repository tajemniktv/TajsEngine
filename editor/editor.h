#pragma once

#include <filesystem>

namespace tajs::editor
    {
    void run(
            std::filesystem::path const & assets,
            std::filesystem::path const & scene,
            bool                          warp,
            bool                          validation,
            bool                          ambient_occlusion,
            std::filesystem::path const & ui_script = {}
            );
    } // namespace tajs::editor
