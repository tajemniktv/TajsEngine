#pragma once

#include "engine/scene/material_properties.h"
#include "engine/platform/image.h"

#include <windows.h>

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tajs::editor {

enum class MaterialWidgetCommand : unsigned { PickColor = 3, ChooseTexture, ClearTexture, ResetTexture };

class MaterialInspector {
public:
    using Edit = std::function<void(scene::EntityId, scene::MaterialProperty, unsigned, std::wstring)>;

    ~MaterialInspector();
    void open(HWND parent, HWND focus_target, HFONT body, HFONT heading, Edit edit);
    void close();
    HWND handle() const { return window_; }
    void set_object(const scene::SceneObject *object, bool always_meters);

private:
    struct Row {
        std::array<HWND, 3> controls{};
        std::array<std::wstring, 3> values{};
        HWND swatch = nullptr;
        HWND slider = nullptr;
        COLORREF color = 0;
        RECT label{};
        std::shared_ptr<const assets::ImageAsset> image;
        platform::RgbaImage preview;
        std::wstring texture_detail;
        std::wstring texture_tooltip;
        bool preview_attempted = false;
        bool visible = false;
        bool overridden = false;
        bool enabled = false;
        bool toggle = false;
    };

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK edit_procedure(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR context);
    static LRESULT CALLBACK slider_procedure(HWND slider, UINT message, WPARAM wparam, LPARAM lparam,
                                             UINT_PTR id, DWORD_PTR context);
    LRESULT message(UINT message, WPARAM wparam, LPARAM lparam);
    void arrange();
    void scroll(int offset);
    void reveal(HWND field);
    void paint(HDC dc);
    void paint_texture(HDC dc, Row &row, const RECT &area);

    HWND window_ = nullptr;
    HWND focus_target_ = nullptr;
    HWND tooltips_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    HBRUSH edit_background_ = nullptr;
    Edit edit_;
    scene::EntityId entity_ = 0;
    std::array<Row, scene::material_property_count> rows_{};
    struct Disclosure {
        HWND control;
        bool expanded = true;
    };
    std::vector<Disclosure> disclosures_;
    int scroll_position_ = 0;
    int content_height_ = 0;
    int wheel_remaining_ = 0;
    bool arranging_ = false;
    bool refreshing_ = false;
};

} // namespace tajs::editor
