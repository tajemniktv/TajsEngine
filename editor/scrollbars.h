#pragma once

#include <windows.h>

namespace tajs::editor::theme {

// Paint the native scrollbar geometry with the editor palette. USER and Comctl32
// still own the range, scrolling, hit testing, and accessibility.
void style_scrollbars(HWND control);

} // namespace tajs::editor::theme
