#pragma once

#include <windows.h>

#include <string>

namespace tajs::editor {

enum class UnsavedDecision { Save, Discard, Cancel };

UnsavedDecision ask_to_save(HWND owner, const std::wstring &prompt);
void show_editor_error(HWND owner, const wchar_t *title, const std::wstring &message);

} // namespace tajs::editor
