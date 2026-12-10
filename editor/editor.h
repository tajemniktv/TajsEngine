#pragma once

#include <filesystem>
#include <functional>

namespace tajs::editor {
using StartupProgress = std::function<void(wchar_t const*)>;

void run(std::filesystem::path const& assets, std::filesystem::path const& scene, bool warp, bool validation, bool ambient_occlusion,
         std::filesystem::path const& ui_script, std::function<void()> launch_gallery, StartupProgress startup = {});
} // namespace tajs::editor
