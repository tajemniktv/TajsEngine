#pragma once

#include <filesystem>

namespace tajs::editor {
void run_ui_gallery(std::filesystem::path const& shaders, bool warp, bool validation, std::filesystem::path const& script_path = {});
} // namespace tajs::editor
