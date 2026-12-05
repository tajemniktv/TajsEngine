#pragma once

#include <filesystem>

namespace tajs::editor
    {
    void run(
            const std::filesystem::path & assets,
            const std::filesystem::path & scene,
            bool                          warp,
            bool                          validation,
            bool                          ambient_occlusion,
            const std::filesystem::path & ui_script = {}
            );
    } // namespace tajs::editor
