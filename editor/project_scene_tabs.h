#pragma once

#include <windows.h>

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::editor {

// A navigator over the project catalog. Scene ownership and switching stay with the editor session.
class ProjectSceneTabs {
public:
    ProjectSceneTabs() = default;
    ~ProjectSceneTabs();
    ProjectSceneTabs(const ProjectSceneTabs &) = delete;
    ProjectSceneTabs &operator=(const ProjectSceneTabs &) = delete;

    void create(HWND parent, HFONT font, std::function<void(int)> open_scene, std::function<void()> show_more,
                std::function<void()> new_scene);
    void close();
    [[nodiscard]] HWND handle() const { return window_; }
    [[nodiscard]] HWND overflow_button() const { return overflow_; }

    void update(std::span<const std::filesystem::path> scenes, const std::filesystem::path &active,
                std::wstring_view scene_name, bool dirty);
    void set_dirty(bool dirty);

private:
    struct Tab {
        std::wstring label;
        int catalog_index;
        bool current;
    };

    void layout();
    void update_button(HWND button, const Tab &tab) const;
    bool draw(const DRAWITEMSTRUCT &item) const;
    static LRESULT CALLBACK procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam);

    HWND window_ = nullptr;
    HWND overflow_ = nullptr;
    HWND add_ = nullptr;
    HFONT font_ = nullptr;
    std::vector<HWND> buttons_;
    std::vector<std::size_t> visible_;
    std::vector<Tab> tabs_;
    std::vector<std::filesystem::path> scenes_;
    std::filesystem::path active_;
    std::wstring scene_name_;
    std::function<void(int)> open_scene_;
    std::function<void()> show_more_;
    std::function<void()> new_scene_;
    bool dirty_ = false;
};

} // namespace tajs::editor
