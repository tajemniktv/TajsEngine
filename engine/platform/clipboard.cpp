#include "engine/platform/clipboard.h"

#include <algorithm>
#include <limits>
#include <memory>

namespace tajs::platform {
namespace {
class ClipboardAccess {
public:
    explicit ClipboardAccess(HWND owner) : opened(OpenClipboard(owner) != FALSE) {}
    ClipboardAccess(ClipboardAccess const&) = delete;
    ClipboardAccess& operator=(ClipboardAccess const&) = delete;
    ~ClipboardAccess() {
        if (opened) {
            CloseClipboard();
        }
    }
    explicit operator bool() const { return opened; }

private:
    bool opened;
};

} // namespace

bool write_clipboard_text(HWND owner, std::wstring_view contents) {
    if (contents.size() >= std::numeric_limits<SIZE_T>::max() / sizeof(wchar_t)) {
        return false;
    }
    auto const bytes = (contents.size() + 1ULL) * sizeof(wchar_t);
    auto const storage = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!storage) {
        return false;
    }
    if (auto* target = static_cast<wchar_t*>(GlobalLock(storage))) {
        if (!contents.empty()) {
            std::ranges::copy(contents, target);
        }
        target[contents.size()] = L'\0';
        GlobalUnlock(storage);
        ClipboardAccess const clipboard(owner);
        if (clipboard && EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, storage)) {
            return true;
        }
    }
    GlobalFree(storage);
    return false;
}

std::wstring read_clipboard_text(HWND owner) {
    ClipboardAccess const clipboard(owner);
    if (!clipboard) {
        return {};
    }
    std::wstring contents;
    if (auto const storage = GetClipboardData(CF_UNICODETEXT)) {
        auto const                                             unlock = [storage](wchar_t const*) { GlobalUnlock(storage); };
        std::unique_ptr<wchar_t const, decltype(unlock)> const source(static_cast<wchar_t const*>(GlobalLock(storage)), unlock);
        if (source) {
            auto const begin = source.get();
            auto const end = begin + GlobalSize(storage) / sizeof(wchar_t);
            contents.assign(begin, std::find(begin, end, L'\0'));
        }
    }
    return contents;
}

} // namespace tajs::platform
