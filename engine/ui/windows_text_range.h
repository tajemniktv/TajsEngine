#pragma once

#include "engine/ui/semantics.h"

#include <windows.h>
#include <oleauto.h>
#include <UIAutomation.h>

#include <functional>
#include <memory>
#include <span>

namespace tajs::ui {
struct AutomationText {
    std::wstring  text;
    TextSemantics edit;
    core::Rect    visible;
    core::Point   origin;
    double        dpi = 1;
    bool          focused = false;
};

struct TextRangeSource {
    std::shared_ptr<void const>                            host;
    std::string                                            id;
    std::function<std::optional<AutomationText>()>         text;
    std::function<HRESULT(IRawElementProviderSimple**)>    element;
    std::function<HRESULT(std::size_t, std::size_t, bool)> select;
};

HRESULT make_text_range(TextRangeSource source, std::size_t first, std::size_t last, ITextRangeProvider** result) noexcept;
HRESULT automation_array(std::span<IUnknown* const> objects, SAFEARRAY** result) noexcept;
} // namespace tajs::ui
