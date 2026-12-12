#pragma once

#include <filesystem>
#include <functional>
#include <memory>

namespace tajs::renderer {
class RenderResources;
}
namespace tajs::platform {
class Window;
}
namespace tajs::runtime {
class PlaySession;
}

namespace tajs::editor {
using PlayWindow = std::function<void(runtime::PlaySession&, std::shared_ptr<renderer::RenderResources> const&, platform::Window&)>;
enum class StartupStage { GraphicsDevice, EditorGraphics, OpeningProject, Ready };
using StartupProgress = std::function<void(StartupStage)>;

void run(std::filesystem::path const& assets, std::filesystem::path const& scene, bool warp, bool validation, bool ambient_occlusion,
         std::filesystem::path const& ui_script, std::function<void()> launch_gallery, PlayWindow play_window,
         StartupProgress startup = {});
} // namespace tajs::editor
