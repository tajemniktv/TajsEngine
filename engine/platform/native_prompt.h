#pragma once

#include <windows.h>
#include <string>

namespace tajs::platform {
// Available even when the graphics backend cannot draw a dialog.
[[nodiscard]] bool confirm_native(HWND owner, std::wstring const& title, std::wstring const& message);
}
