#pragma once

#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"

#include <array>

namespace tajs::editor {

constexpr int no_selection = -1;
constexpr int light_selection = -2;

enum class Action : unsigned {
    Open = 100, Save, SaveAs, NewScene, Courtyard, Fixture, Capture, Close, OpenFile,
    Undo, Redo, SelectTool, MoveTool, AddBox, AddColumn, DeleteObject, OpenColor, UseCamera,
    Bookmark, RestoreCamera, ResetCamera,
    Hard = 200, Filtered, Soft,
    ShadowMap = 300, Visibility, Lighting, Occlusion, ToggleOcclusion,
    SelectObject = 400, CommitField, CancelField
};

enum class Field : unsigned { Name, X, Y, Z, Width, Height, Depth, Roughness, Metallic, Count };

struct Event {
    Action action;
    int index = 0;
    std::wstring value{};
};

class Workspace {
public:
    explicit Workspace(platform::Window &window);
    ~Workspace();
    Workspace(const Workspace &) = delete;
    Workspace &operator=(const Workspace &) = delete;

    std::vector<Event> take_events();
    void set_scene(const renderer::SceneDocument &document);
    void set_inspector(const renderer::SceneDocument &document, int selection);
    void set_view(std::wstring scene_name, bool dirty, bool move_tool, bool can_undo, bool can_redo,
                  renderer::FrameOptions frame);
    void set_status(std::wstring message);
    void set_timings(const renderer::PassTimings &timings);
    void show_open_menu();
    std::optional<DirectX::XMFLOAT3> pick_color(DirectX::XMFLOAT3 color);

private:
    struct Button {
        Action action;
        HWND handle;
    };

    HWND button(Action action, const wchar_t *label);
    HWND control(const wchar_t *type, const wchar_t *text, unsigned id, DWORD style);
    HWND button_handle(Action action) const;
    std::optional<LRESULT> message(UINT type, WPARAM wparam, LPARAM lparam);
    void layout();
    void paint();
    void paint_control(const DRAWITEMSTRUCT &item) const;
    void set_field(Field field, const std::wstring &value, bool visible);
    static LRESULT CALLBACK edit_message(HWND field, UINT message, WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR context);

    platform::Window &window_;
    std::vector<Button> buttons_;
    std::array<HWND, static_cast<unsigned>(Field::Count)> fields_{};
    HWND outliner_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    HFONT title_ = nullptr;
    HBRUSH field_background_ = nullptr;
    HBRUSH panel_background_ = nullptr;
    std::vector<Event> events_;
    std::vector<bool> columns_;
    std::wstring scene_name_;
    std::wstring object_kind_;
    std::wstring status_;
    std::wstring timing_label_;
    COLORREF color_ = 0;
    RECT center_{};
    unsigned count_ = 0;
    int selection_ = no_selection;
    bool move_tool_ = false;
    renderer::FrameOptions frame_;
};

} // namespace tajs::editor
