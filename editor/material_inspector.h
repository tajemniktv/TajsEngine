#pragma once

#include "engine/scene/material_properties.h"

#include <windows.h>

#include <array>
#include <functional>
#include <string>

namespace tajs::editor {

enum class MaterialPage { Surface, Optics, Textures };

class MaterialInspector {
public:
    using Edit = std::function<void(scene::EntityId, scene::MaterialProperty, unsigned, std::wstring)>;

    ~MaterialInspector();
    void open(HWND parent, HWND focus_target, HFONT body, HFONT heading, Edit edit);
    void close();
    HWND handle() const { return window_; }
    HWND property_control(scene::MaterialProperty property) const;
    void set_object(const scene::SceneObject *object, bool always_meters);
    void set_page(MaterialPage page);

private:
    struct Row {
        std::array<HWND, 3> controls{};
        std::array<std::wstring, 3> values{};
        RECT label{};
        bool overridden = false;
        bool enabled = false;
        bool toggle = false;
    };

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK edit_procedure(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR context);
    LRESULT message(UINT message, WPARAM wparam, LPARAM lparam);
    void arrange();
    void scroll(int offset);
    void reveal(HWND field);
    void paint(HDC dc) const;

    HWND window_ = nullptr;
    HWND focus_target_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    HBRUSH edit_background_ = nullptr;
    Edit edit_;
    scene::EntityId entity_ = 0;
    std::array<Row, scene::material_property_count> rows_{};
    MaterialPage page_ = MaterialPage::Surface;
    std::array<int, 3> scroll_positions_{};
    int content_height_ = 0;
    int wheel_remaining_ = 0;
    bool arranging_ = false;
    bool refreshing_ = false;
};

} // namespace tajs::editor
