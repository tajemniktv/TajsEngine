#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace tajs::platform {
bool write_clipboard_text(HWND owner, std::wstring_view contents);
std::wstring read_clipboard_text(HWND owner);
} // namespace tajs::platform
