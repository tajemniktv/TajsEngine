#include "engine/ui/windows_text_range.h"

#include "engine/ui/tajs_ui.h"
#include "engine/ui/text_layout.h"

#include <oleauto.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <limits>
#include <new>
#include <utility>

namespace tajs::ui {
namespace {
using Microsoft::WRL::ComPtr;
MIDL_INTERFACE("820c28fd-f998-479b-9944-95d8e6e9eb33") LocalTextRange : public IUnknown{};

std::shared_ptr<TextGeometrySnapshot const> ensure_geometry(AutomationText const& view) {
    if (view.edit.geometry) {
        return view.edit.geometry;
    }
    auto const style = view.edit.style ? view.edit.style : resolve_text_style(TextRole::Control);
    auto const clip = view.edit.clipped.empty() ? view.visible : view.edit.clipped;
    return make_text_geometry_snapshot(view.text, view.text, 0, 0, 0, view.edit.interior, clip, view.edit.scroll, style, true);
}

std::vector<core::Rect> merged_local_boxes(TextGeometrySnapshot const& geometry, std::size_t first, std::size_t last) {
    if (last <= first) {
        return {};
    }
    std::vector<TextVisualFragment> matching;
    for (auto const& frag : geometry.fragments) {
        bool const preedit_overlap = geometry.preedit_length > 0ULL && frag.display_first >= geometry.replace_first &&
                                     frag.display_last <= geometry.replace_first + geometry.preedit_length &&
                                     geometry.replace_first < last &&
                                     std::max(geometry.replace_first + 1ULL, geometry.replace_last) > first;
        if ((frag.logical_first < last && frag.logical_last > first) || preedit_overlap) {
            matching.push_back(frag);
        }
    }
    if (matching.empty()) {
        return {};
    }
    // Sort visually left-to-right per line so contiguous visual runs merge cleanly while disjoint bidi runs stay separate.
    std::ranges::sort(matching, [](TextVisualFragment const& a, TextVisualFragment const& b) {
        if (std::abs(a.local.y - b.local.y) > 0.5F) {
            return a.local.y < b.local.y;
        }
        return a.local.x < b.local.x;
    });
    std::vector<core::Rect> merged;
    for (auto const& frag : matching) {
        if (frag.local.width <= 0.F || frag.local.height <= 0.F) {
            continue;
        }
        if (!merged.empty() && std::abs(merged.back().y - frag.local.y) < 0.1F &&
            std::abs(merged.back().height - frag.local.height) < 0.1F && frag.local.x <= merged.back().right() + 0.15F &&
            frag.local.right() >= merged.back().x - 0.15F) {
            float const left = std::min(merged.back().x, frag.local.x);
            float const right = std::max(merged.back().right(), frag.local.right());
            merged.back().x = left;
            merged.back().width = right - left;
        } else {
            merged.push_back(frag.local);
        }
    }
    return merged;
}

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
            auto const  geometry = ensure_geometry(view);
            auto const& area = geometry->interior;
            auto const  clip_dip = geometry->clipped.empty() ? intersect(area, view.visible) : intersect(geometry->clipped, view.visible);
            std::vector<double> bounds;
            for (auto local_rect : merged_local_boxes(*geometry, first_, last_)) {
                core::Rect client_dip{.x = area.x + local_rect.x - geometry->scroll,
                                      .y = area.y + local_rect.y,
                                      .width = local_rect.width,
                                      .height = local_rect.height};
                client_dip = intersect(intersect(client_dip, area), clip_dip);
                if (!client_dip.empty()) {
                    bounds.insert(bounds.end(),
                                  {static_cast<double>(view.origin.x) + static_cast<double>(client_dip.x) * view.dpi,
                                   static_cast<double>(view.origin.y) + static_cast<double>(client_dip.y) * view.dpi,
                                   static_cast<double>(client_dip.width) * view.dpi, static_cast<double>(client_dip.height) * view.dpi});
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
            set_position(endpoint, clamp_utf16_boundary(view.text, std::min(other->position(target_endpoint), view.text.size())));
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
        first_ = clamp_utf16_boundary(view->text, std::min(first_, view->text.size()));
        last_ = clamp_utf16_boundary(view->text, std::clamp(last_, first_, view->text.size()));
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
        auto const geometry = ensure_geometry(view);
        if (unit == TextUnit_Character && !geometry->cluster_boundaries.empty()) {
            return geometry->cluster_boundaries;
        }
        if (unit == TextUnit_Word && !geometry->word_boundaries.empty()) {
            return geometry->word_boundaries;
        }
        std::vector<std::size_t> result{0};
        if (result.back() != view.text.size()) {
            result.push_back(view.text.size());
        }
        return result;
    }

    TextRangeSource    source_;
    std::size_t        first_;
    std::size_t        last_;
    std::atomic<ULONG> refs_{1};
};
} // namespace

HRESULT automation_array(std::span<IUnknown* const> objects, SAFEARRAY** result) noexcept {
    *result = nullptr;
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

HRESULT make_text_range(TextRangeSource source, std::size_t first, std::size_t last, ITextRangeProvider** result) noexcept {
    *result = new (std::nothrow) Range(std::move(source), first, last);
    return *result ? S_OK : E_OUTOFMEMORY;
}
} // namespace tajs::ui
