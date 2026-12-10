#include "engine/ui/windows_text_range.h"

#include "engine/ui/text_layout.h"

#include <oleauto.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <limits>
#include <new>
#include <utility>

namespace tajs::ui {
namespace {
using Microsoft::WRL::ComPtr;
MIDL_INTERFACE("820c28fd-f998-479b-9944-95d8e6e9eb33") LocalTextRange : public IUnknown{};

class Range final : public ITextRangeProvider, public LocalTextRange {
public:
    Range(TextRangeSource source, std::size_t first, std::size_t last) : source_(std::move(source)), first_(first), last_(last) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) {
            return E_POINTER;
        }
        *result = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(ITextRangeProvider)) {
            *result = static_cast<ITextRangeProvider*>(this);
        } else if (iid == __uuidof(LocalTextRange)) {
            *result = static_cast<LocalTextRange*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto const remaining = --refs_;
        if (!remaining) {
            delete this;
        }
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Clone(ITextRangeProvider** out) override { return make_text_range(source_, first_, last_, out); }

    HRESULT STDMETHODCALLTYPE Compare(ITextRangeProvider* target, BOOL* result) override {
        auto other = local(target);
        *result = other && first_ == other->first_ && last_ == other->last_;
        return target ? S_OK : E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE CompareEndpoints(TextPatternRangeEndpoint endpoint, ITextRangeProvider* target,
                                               TextPatternRangeEndpoint target_endpoint, int* result) override {
        auto other = local(target);
        if (!other) {
            return E_INVALIDARG;
        }
        auto const a = position(endpoint);
        auto const b = other->position(target_endpoint);
        *result = a == b ? 0 : a < b ? -1 : 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ExpandToEnclosingUnit(TextUnit unit) override {
        return read([&](AutomationText const& view) {
            auto const boundaries = units(view, unit);
            auto const at = containing(boundaries, first_);
            first_ = boundaries[at];
            last_ = boundaries[std::min(at + 1, boundaries.size() - 1)];
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID attribute, VARIANT value, BOOL, ITextRangeProvider** result) override {
        *result = nullptr;
        return read([&](AutomationText const& view) {
            if (attribute == UIA_IsReadOnlyAttributeId && value.vt == VT_BOOL && (value.boolVal == VARIANT_TRUE) == view.edit.read_only) {
                return Clone(result);
            }
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE FindText(BSTR text, BOOL backward, BOOL ignore_case, ITextRangeProvider** result) override {
        *result = nullptr;
        if (!text || SysStringLen(text) == 0) {
            return E_INVALIDARG;
        }
        return read([&](AutomationText const& view) {
            auto         value = view.text.substr(first_, last_ - first_);
            std::wstring query(text, SysStringLen(text));
            if (ignore_case) {
                auto lower = [](std::wstring& word) {
                    std::ranges::transform(word, word.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
                };
                lower(value);
                lower(query);
            }
            auto const match = backward ? value.rfind(query) : value.find(query);
            return match == std::wstring::npos ? S_OK : make_text_range(source_, first_ + match, first_ + match + query.size(), result);
        });
    }

    HRESULT STDMETHODCALLTYPE GetAttributeValue(TEXTATTRIBUTEID attribute, VARIANT* result) override {
        VariantInit(result);
        return read([&](AutomationText const& view) {
            if (attribute == UIA_IsReadOnlyAttributeId) {
                result->vt = VT_BOOL;
                result->boolVal = view.edit.read_only ? VARIANT_TRUE : VARIANT_FALSE;
            } else {
                result->vt = VT_UNKNOWN;
                return UiaGetReservedNotSupportedValue(&result->punkVal);
            }
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE GetBoundingRectangles(SAFEARRAY** result) override {
        *result = nullptr;
        return read([&](AutomationText const& view) {
            auto const&         area = view.edit.interior;
            TextLine const      line(view.text, area.height, view.edit.font_size);
            std::vector<double> bounds;
            for (auto rect : line.selection(first_, last_)) {
                rect.x += area.x - view.edit.scroll;
                rect.y += area.y;
                rect = intersect(intersect(rect, area), view.visible);
                if (!rect.empty()) {
                    bounds.insert(bounds.end(), {view.origin.x + rect.x * view.dpi, view.origin.y + rect.y * view.dpi,
                                                 rect.width * view.dpi, rect.height * view.dpi});
                }
            }
            auto* array = SafeArrayCreateVector(VT_R8, 0, static_cast<ULONG>(bounds.size()));
            if (!array) {
                return E_OUTOFMEMORY;
            }
            for (LONG index = 0; index < static_cast<LONG>(bounds.size()); ++index) {
                auto const status = SafeArrayPutElement(array, &index, &bounds[static_cast<std::size_t>(index)]);
                if (FAILED(status)) {
                    SafeArrayDestroy(array);
                    return status;
                }
            }
            *result = array;
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE GetEnclosingElement(IRawElementProviderSimple** result) override { return source_.element(result); }

    HRESULT STDMETHODCALLTYPE GetText(int maximum, BSTR* result) override {
        *result = nullptr;
        if (maximum < -1) {
            return E_INVALIDARG;
        }
        return read([&](AutomationText const& view) {
            auto const length = maximum < 0 ? last_ - first_ : std::min(last_ - first_, static_cast<std::size_t>(maximum));
            if (length > std::numeric_limits<UINT>::max()) {
                return E_OUTOFMEMORY;
            }
            *result = SysAllocStringLen(view.text.data() + first_, static_cast<UINT>(length));
            return *result ? S_OK : E_OUTOFMEMORY;
        });
    }

    HRESULT STDMETHODCALLTYPE Move(TextUnit unit, int count, int* result) override {
        *result = 0;
        return read([&](AutomationText const& view) {
            if (!count) {
                return S_OK;
            }
            bool const empty = first_ == last_;
            auto const boundaries = units(view, unit);
            auto const start = containing(boundaries, first_);
            auto const limit = boundaries.size() - 1;
            auto const next = advance(start, limit - (!empty && limit != 0), count);
            first_ = boundaries[next];
            last_ = empty ? first_ : boundaries[std::min(next + 1, limit)];
            *result = static_cast<int>(static_cast<std::ptrdiff_t>(next) - static_cast<std::ptrdiff_t>(start));
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(TextPatternRangeEndpoint endpoint, TextUnit unit, int count, int* result) override {
        *result = 0;
        return read([&](AutomationText const& view) {
            auto const boundaries = units(view, unit);
            auto const start = containing(boundaries, position(endpoint));
            auto const next = advance(start, boundaries.size() - 1, count);
            set_position(endpoint, boundaries[next]);
            *result = static_cast<int>(static_cast<std::ptrdiff_t>(next) - static_cast<std::ptrdiff_t>(start));
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE MoveEndpointByRange(TextPatternRangeEndpoint endpoint, ITextRangeProvider* target,
                                                  TextPatternRangeEndpoint target_endpoint) override {
        auto other = local(target);
        if (!other) {
            return E_INVALIDARG;
        }
        return read([&](AutomationText const& view) {
            set_position(endpoint, std::min(other->position(target_endpoint), view.text.size()));
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE Select() override {
        return read([&](AutomationText const&) { return source_.select(first_, last_, false); });
    }
    HRESULT STDMETHODCALLTYPE AddToSelection() override { return UIA_E_INVALIDOPERATION; }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override { return UIA_E_INVALIDOPERATION; }
    HRESULT STDMETHODCALLTYPE ScrollIntoView(BOOL align_to_top) override {
        return read([&](AutomationText const&) {
            auto const caret = align_to_top ? first_ : last_;
            return source_.select(caret, caret, true);
        });
    }
    HRESULT STDMETHODCALLTYPE GetChildren(SAFEARRAY** result) override { return automation_array({}, result); }

private:
    template <class Read> HRESULT read(Read read_view) noexcept try {
        auto view = source_.text();
        if (!view) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        first_ = std::min(first_, view->text.size());
        last_ = std::clamp(last_, first_, view->text.size());
        return read_view(*view);
    } catch (std::bad_alloc const&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }

    ComPtr<LocalTextRange> identity(ITextRangeProvider* target) const {
        ComPtr<LocalTextRange> result;
        if (target) {
            target->QueryInterface(IID_PPV_ARGS(result.GetAddressOf()));
        }
        return result;
    }

    struct Local {
        ComPtr<LocalTextRange> hold;
        Range* operator->() const { return static_cast<Range*>(hold.Get()); }
        explicit operator bool() const { return static_cast<bool>(hold); }
    };

    Local local(ITextRangeProvider* target) const {
        auto        result = identity(target);
        auto const* other = static_cast<Range*>(result.Get());
        return other && other->source_.host == source_.host && other->source_.id == source_.id ? Local{std::move(result)} : Local{};
    }

    std::size_t position(TextPatternRangeEndpoint endpoint) const { return endpoint == TextPatternRangeEndpoint_Start ? first_ : last_; }
    void set_position(TextPatternRangeEndpoint endpoint, std::size_t index) {
        if (endpoint == TextPatternRangeEndpoint_Start) {
            first_ = index;
            last_ = std::max(last_, first_);
        } else {
            last_ = index;
            first_ = std::min(first_, last_);
        }
    }

    static std::size_t containing(std::vector<std::size_t> const& boundaries, std::size_t position) {
        return static_cast<std::size_t>(std::ranges::upper_bound(boundaries, position) - boundaries.begin() - 1);
    }
    static std::size_t advance(std::size_t index, std::size_t limit, int step) {
        auto const next = static_cast<std::int64_t>(index) + step;
        return static_cast<std::size_t>(std::clamp<std::int64_t>(next, 0, static_cast<std::int64_t>(limit)));
    }
    static std::vector<std::size_t> units(AutomationText const& view, TextUnit unit) {
        std::vector<std::size_t> result{0};
        auto const&              value = view.text;
        if (unit == TextUnit_Character || unit == TextUnit_Word) {
            TextLine const line(value, view.edit.interior.height, view.edit.font_size);
            for (std::size_t index = 0; index < value.size();) {
                auto const next = std::max(index + 1, line.next(index));
                bool const word_start = next < value.size() && std::iswspace(value[index]) && !std::iswspace(value[next]);
                if (unit == TextUnit_Character || word_start) {
                    result.push_back(next);
                }
                index = next;
            }
        }
        if (result.back() != value.size()) {
            result.push_back(value.size());
        }
        return result;
    }

    TextRangeSource    source_;
    std::size_t        first_;
    std::size_t        last_;
    std::atomic<ULONG> refs_{1};
};
} // namespace

HRESULT make_text_range(TextRangeSource source, std::size_t first, std::size_t last, ITextRangeProvider** result) noexcept try {
    *result = nullptr;
    *result = new Range(std::move(source), first, last);
    return S_OK;
} catch (std::bad_alloc const&) {
    return E_OUTOFMEMORY;
} catch (...) {
    return E_FAIL;
}

HRESULT automation_array(std::span<IUnknown* const> objects, SAFEARRAY** result) noexcept {
    *result = nullptr;
    if (objects.size() > static_cast<std::size_t>(std::numeric_limits<LONG>::max())) {
        return E_OUTOFMEMORY;
    }
    auto* array = SafeArrayCreateVector(VT_UNKNOWN, 0, static_cast<ULONG>(objects.size()));
    if (!array) {
        return E_OUTOFMEMORY;
    }
    for (LONG index = 0; index < static_cast<LONG>(objects.size()); ++index) {
        auto const status = SafeArrayPutElement(array, &index, objects[static_cast<std::size_t>(index)]);
        if (FAILED(status)) {
            SafeArrayDestroy(array);
            return status;
        }
    }
    *result = array;
    return S_OK;
}
} // namespace tajs::ui
