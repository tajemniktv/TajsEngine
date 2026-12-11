#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace tajs::editor {
enum class StartupStage;
}

namespace tajs::application {
struct SelectedProject {
    std::filesystem::path path;
    std::wstring          name;
};

SelectedProject select_project();

class EditorStartupWindow {
public:
    explicit EditorStartupWindow(std::wstring name);
    ~EditorStartupWindow();
    EditorStartupWindow(EditorStartupWindow const&) = delete;
    EditorStartupWindow& operator=(EditorStartupWindow const&) = delete;

    void update(editor::StartupStage stage);

private:
    struct View;
    std::unique_ptr<View> view_;
};
} // namespace tajs::application
