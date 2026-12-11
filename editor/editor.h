#pragma once

#include <filesystem>
#include <functional>

namespace tajs::editor {
enum class StartupStage { GraphicsDevice, EditorGraphics, OpeningProject, Ready };
using StartupProgress = std::function<void(StartupStage)>;

void run(std::filesystem::path const& assets, std::filesystem::path const& scene, bool warp, bool validation, bool ambient_occlusion,
         std::filesystem::path const& ui_script, std::function<void()> launch_gallery, StartupProgress startup = {});
} // namespace tajs::editor
