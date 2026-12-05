#pragma once

#include "editor/editor_theme.h"

#include <uxtheme.h>

#include <stdexcept>
#include <string>

namespace tajs::editor::controls {

inline HWND create(HWND parent, HFONT font, const wchar_t *type, const wchar_t *caption, unsigned id, DWORD style) {
    const auto control = CreateWindowExW(0, type, caption, style | WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent,
                                          reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                                          GetModuleHandleW(nullptr), nullptr);
    if (!control) {
        throw std::runtime_error("Could not create an editor control.");
    }
    SetWindowTheme(control, L"", L"");
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    return control;
}

inline std::wstring control_text(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring result(static_cast<std::size_t>(length) + 1, L'\0');
    result.resize(GetWindowTextW(control, result.data(), length + 1));
    return result;
}

inline bool contains(std::wstring_view value, std::wstring_view query) {
    if (query.empty()) {
        return true;
    }
    const auto length = static_cast<int>(query.size());
    for (std::size_t offset = 0; offset + query.size() <= value.size(); ++offset) {
        if (CompareStringOrdinal(value.data() + offset, length, query.data(), length, TRUE) == CSTR_EQUAL) {
            return true;
        }
    }
    return false;
}

inline HWND search_field(HWND parent, HFONT font, unsigned id, const wchar_t *hint) {
    const auto control = create(parent, font, L"EDIT", L"", id, ES_AUTOHSCROLL | WS_TABSTOP);
    SendMessageW(control, EM_SETLIMITTEXT, 128, 0);
    SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
    SendMessageW(control, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(hint));
    SetWindowSubclass(control, theme::search_message, 1, reinterpret_cast<DWORD_PTR>(hint));
    return control;
}

} // namespace tajs::editor::controls
