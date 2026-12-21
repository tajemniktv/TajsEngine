#pragma once

#include <filesystem>
#include <functional>

namespace tajs::editor {
class EditorWindow;
class LevelViewport;
struct SceneDocumentViewState;
}
namespace tajs::graphics {
class Device;
}
namespace tajs::test {
struct SceneViewport {
    editor::EditorWindow&           host;
    editor::LevelViewport&          viewport;
    editor::SceneDocumentViewState& view;
};

// Called between completed recording batches. Return false to close both windows.
using ViewportProbe = std::function<bool(graphics::Device&, SceneViewport, SceneViewport)>;
void run_viewport_editor(std::filesystem::path const& shaders, std::filesystem::path const& project, ViewportProbe const& probe);
}
