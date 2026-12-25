#include "tests/support/environment.h"

#include "engine/platform/window.h"
#include "engine/ui/gallery_examples.h"
#include "engine/ui/text_layout.h"
#include "engine/ui/windows_automation.h"
#include "engine/ui/windows_text_range.h"

#include <UIAutomation.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <string_view>
#include <thread>

namespace {
using Microsoft::WRL::ComPtr;

// Independent DirectWrite oracle using IDWriteFactory directly rather than TextLine.
std::vector<DWRITE_HIT_TEST_METRICS> directwrite_hit_ranges(std::wstring_view text, std::wstring const& family, float em_dip,
                                                            unsigned weight, float width, float height, std::size_t first,
                                                            std::size_t last) {
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(tajs::ui::text_factory().CreateTextFormat(family.c_str(), nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight),
                                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, em_dip, L"",
                                                         format.GetAddressOf()))) {
        return {};
    }
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(tajs::ui::text_factory().CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(), width, height,
                                                         layout.GetAddressOf()))) {
        return {};
    }
    UINT32 count = 0;
    layout->HitTestTextRange(static_cast<UINT32>(first), static_cast<UINT32>(last - first), 0.F, 0.F, nullptr, 0, &count);
    std::vector<DWRITE_HIT_TEST_METRICS> out(count);
    if (count > 0 && SUCCEEDED(layout->HitTestTextRange(static_cast<UINT32>(first), static_cast<UINT32>(last - first), 0.F, 0.F, out.data(),
                                                        count, &count))) {
        out.resize(count);
    } else {
        out.clear();
    }
    return out;
}

std::vector<double> read_safe_array_doubles(SAFEARRAY* array) {
    if (!array) {
        return {};
    }
    LONG lower = 0, upper = -1;
    if (FAILED(SafeArrayGetLBound(array, 1, &lower)) || FAILED(SafeArrayGetUBound(array, 1, &upper)) || upper < lower) {
        return {};
    }
    std::vector<double> out(static_cast<std::size_t>(upper - lower + 1));
    for (LONG i = lower; i <= upper; ++i) {
        double value = 0.0;
        SafeArrayGetElement(array, &i, &value);
        out[static_cast<std::size_t>(i - lower)] = value;
    }
    return out;
}
} // namespace

TEST(UiAutomationText, RangeBoundsFollowFieldFontSize) {
    using namespace tajs::ui;
    RoleOverride const large_override{.em_dip = 27.F};
    auto const         style = resolve_text_style(TextRole::Body, {}, nullptr, &large_override);
    for (double const dpi : {1.25, 2.0}) {
        Rect const           interior{10.F, 12.F, 280.F, 46.F};
        Rect const           visible{10.F, 12.F, 120.F, 46.F}; // partial clip on the right
        float const          scroll = 14.F;
        std::wstring         text = L"Wide text sample";
        auto const           snapshot = make_text_geometry_snapshot(text, text, 0, 0, 0, interior, visible, scroll, style, true);
        AutomationText const view{
            .text = text,
            .edit = {.interior = interior, .clipped = visible, .scroll = scroll, .style = style, .geometry = snapshot},
            .visible = visible,
            .origin = {50.F, 80.F},
            .dpi = dpi,
            .focused = true};
        ComPtr<ITextRangeProvider> range;
        TextRangeSource            source{
            .host = {}, .id = "test.field", .text = [&view] { return std::optional(view); }, .element = {}, .select = {}};
        ASSERT_EQ(make_text_range(std::move(source), 0, text.size(), range.GetAddressOf()), S_OK);
        SAFEARRAY* raw = nullptr;
        ASSERT_EQ(range->GetBoundingRectangles(&raw), S_OK);
        std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> bounds(raw, &SafeArrayDestroy);
        auto const                                              rects = read_safe_array_doubles(bounds.get());
        ASSERT_EQ(rects.size(), 4U);

        auto const oracle = directwrite_hit_ranges(text, style->effective_family, style->effective_em_dip, style->effective_weight, 65536.F,
                                                   interior.height, 0, text.size());
        ASSERT_FALSE(oracle.empty());
        Rect const client_rect{interior.x + oracle.front().left - scroll, interior.y + oracle.front().top, oracle.front().width,
                               oracle.front().height};
        Rect const clipped = intersect(client_rect, visible);
        ASSERT_FALSE(clipped.empty());
        EXPECT_NEAR(rects[0], view.origin.x + clipped.x * dpi, 0.5);
        EXPECT_NEAR(rects[1], view.origin.y + clipped.y * dpi, 0.5);
        EXPECT_NEAR(rects[2], clipped.width * dpi, 0.5);
        EXPECT_NEAR(rects[3], clipped.height * dpi, 0.5);
    }

    // Mixed bidi produces visual fragments without losing logical characters.
    std::wstring const bidi = L"abc \u05d0\u05d1\u05d2 123";
    auto const         control = resolve_text_style(TextRole::Control);
    auto const         bidi_snap = make_text_geometry_snapshot(bidi, bidi, 0, 0, 0, {0, 0, 260, 28}, {0, 0, 260, 28}, 0.F, control, true);
    EXPECT_TRUE(std::ranges::any_of(bidi_snap->fragments, [](TextVisualFragment const& f) { return f.rtl; }));
    EXPECT_TRUE(std::ranges::any_of(bidi_snap->fragments, [](TextVisualFragment const& f) { return !f.rtl; }));

    // Inactive ellipsized field exposes full value while omitting trimmed characters and ellipsis inline object from fragments.
    std::wstring const long_text = L"Very long inactive field value that must be ellipsized cleanly";
    auto const ellip_snap = make_text_geometry_snapshot(long_text, long_text, 0, 0, 0, {0, 0, 72, 26}, {0, 0, 72, 26}, 0.F, control, false);
    EXPECT_EQ(ellip_snap->logical_length, long_text.size());
    EXPECT_TRUE(ellip_snap->ellipsized);
    EXPECT_LT(ellip_snap->fragments.size(), long_text.size());

    // IME preedit display-to-logical mapping maps preedit hits to replace_first and shifts subsequent offsets.
    auto const ime_snap =
        make_text_geometry_snapshot(L"hello world", L"he\u65e5\u672c world", 2, 5, 2, {0, 0, 200, 26}, {0, 0, 200, 26}, 0.F, control, true);
    EXPECT_EQ(ime_snap->display_to_logical(1), 1U);
    EXPECT_EQ(ime_snap->display_to_logical(3), 2U);
    EXPECT_EQ(ime_snap->display_to_logical(4), 5U);
    EXPECT_EQ(ime_snap->display_to_logical(5), 6U);
}

namespace {
using namespace std::chrono_literals;
using Microsoft::WRL::ComPtr;

class Client {
public:
    explicit Client(HWND window) : initialized_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        if (initialized_ &&
            SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(client_.GetAddressOf())))) {
            client_->ElementFromHandle(window, root_.GetAddressOf());
        }
    }

    ~Client() {
        root_.Reset();
        client_.Reset();
        if (initialized_) {
            CoUninitialize();
        }
    }

    [[nodiscard]] IUIAutomationElement* root() const { return root_.Get(); }

    ComPtr<IUIAutomationElement> find(wchar_t const* id) const {
        VARIANT value{};
        value.vt = VT_BSTR;
        value.bstrVal = SysAllocString(id);
        ComPtr<IUIAutomationCondition> match;
        auto const                     status = client_->CreatePropertyCondition(UIA_AutomationIdPropertyId, value, match.GetAddressOf());
        VariantClear(&value);
        ComPtr<IUIAutomationElement> result;
        if (SUCCEEDED(status)) {
            root_->FindFirst(TreeScope_Descendants, match.Get(), result.GetAddressOf());
        }
        return result;
    }

private:
    bool                         initialized_;
    ComPtr<IUIAutomation>        client_;
    ComPtr<IUIAutomationElement> root_;
};

template <class Pattern> ComPtr<Pattern> pattern(IUIAutomationElement* element, PATTERNID type) {
    ComPtr<Pattern> result;
    if (element) {
        element->GetCurrentPatternAs(type, IID_PPV_ARGS(result.GetAddressOf()));
    }
    return result;
}

template <class Predicate> bool eventually(Predicate predicate) {
    auto const deadline = std::chrono::steady_clock::now() + 4s;
    do {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(15ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

bool show(Client const& client, wchar_t const* page, wchar_t const* sample) {
    auto button = client.find(page);
    auto invoke = pattern<IUIAutomationInvokePattern>(button.Get(), UIA_InvokePatternId);
    return invoke && SUCCEEDED(invoke->Invoke()) && eventually([&] { return static_cast<bool>(client.find(sample)); });
}

void verify_gallery_patterns(HWND window) {
    Client client(window);
    ASSERT_NE(client.root(), nullptr);
    ASSERT_TRUE(show(client, L"gallery.page.actions", L"actions.mixed"));
    auto toggle = pattern<IUIAutomationTogglePattern>(client.find(L"actions.mixed").Get(), UIA_TogglePatternId);
    ASSERT_TRUE(toggle);
    ToggleState current{};
    ASSERT_EQ(toggle->get_CurrentToggleState(&current), S_OK);
    EXPECT_EQ(current, ToggleState_Indeterminate);
    ASSERT_EQ(toggle->Toggle(), S_OK);
    EXPECT_TRUE(eventually([&] { return SUCCEEDED(toggle->get_CurrentToggleState(&current)) && current == ToggleState_On; }));

    auto expand = pattern<IUIAutomationExpandCollapsePattern>(client.find(L"actions.disclosure").Get(), UIA_ExpandCollapsePatternId);
    ASSERT_TRUE(expand);
    ASSERT_EQ(expand->Collapse(), S_OK);
    EXPECT_TRUE(eventually([&] {
        ExpandCollapseState state{};
        return SUCCEEDED(expand->get_CurrentExpandCollapseState(&state)) && state == ExpandCollapseState_Collapsed &&
               !client.find(L"actions.child");
    }));

    ASSERT_TRUE(show(client, L"gallery.page.fields", L"fields.slider"));
    auto slider = pattern<IUIAutomationRangeValuePattern>(client.find(L"fields.slider").Get(), UIA_RangeValuePatternId);
    ASSERT_TRUE(slider);
    ASSERT_EQ(slider->SetValue(.73), S_OK);
    EXPECT_TRUE(eventually([&] {
        double value = 0;
        return SUCCEEDED(slider->get_CurrentValue(&value)) && std::abs(value - .73) < .001;
    }));
    auto field = client.find(L"fields.text");
    auto text = pattern<IUIAutomationTextPattern2>(field.Get(), UIA_TextPattern2Id);
    ASSERT_TRUE(text);
    ComPtr<IUIAutomationTextRange> range;
    ASSERT_EQ(text->get_DocumentRange(range.GetAddressOf()), S_OK);
    ASSERT_TRUE(range);
    BSTR content = nullptr;
    ASSERT_EQ(range->GetText(-1, &content), S_OK);
    EXPECT_STREQ(content, L"Select this text");
    SysFreeString(content);
    ASSERT_EQ(range->Select(), S_OK);
    EXPECT_TRUE(eventually([&] {
        ComPtr<IUIAutomationTextRangeArray> selection;
        if (FAILED(text->GetSelection(selection.GetAddressOf())) || !selection) {
            return false;
        }
        ComPtr<IUIAutomationTextRange> selected;
        if (FAILED(selection->GetElement(0, selected.GetAddressOf())) || !selected) {
            return false;
        }
        BSTR       value = nullptr;
        bool const matches = SUCCEEDED(selected->GetText(-1, &value)) && value && std::wstring_view(value) == L"Select this text";
        SysFreeString(value);
        return matches;
    }));

    ASSERT_TRUE(show(client, L"gallery.page.lists", L"lists.rows"));
    auto list = client.find(L"lists.rows");
    auto scroll = pattern<IUIAutomationScrollPattern>(list.Get(), UIA_ScrollPatternId);
    auto selection = pattern<IUIAutomationSelectionPattern>(list.Get(), UIA_SelectionPatternId);
    auto last = client.find(L"lists.row.200");
    ASSERT_TRUE(scroll);
    ASSERT_TRUE(selection);
    ASSERT_TRUE(last);
    BOOL offscreen = FALSE;
    ASSERT_EQ(last->get_CurrentIsOffscreen(&offscreen), S_OK);
    EXPECT_TRUE(offscreen);
    auto reveal = pattern<IUIAutomationScrollItemPattern>(last.Get(), UIA_ScrollItemPatternId);
    auto item = pattern<IUIAutomationSelectionItemPattern>(last.Get(), UIA_SelectionItemPatternId);
    ASSERT_TRUE(reveal);
    ASSERT_TRUE(item);
    ASSERT_EQ(reveal->ScrollIntoView(), S_OK);
    EXPECT_TRUE(eventually([&] {
        auto updated = client.find(L"lists.row.200");
        BOOL hidden = TRUE;
        return updated && SUCCEEDED(updated->get_CurrentIsOffscreen(&hidden)) && !hidden;
    }));
    ASSERT_EQ(item->Select(), S_OK);
    EXPECT_TRUE(eventually([&] {
        ComPtr<IUIAutomationElementArray> values;
        int                               count = 0;
        return SUCCEEDED(selection->GetCurrentSelection(values.GetAddressOf())) && values && SUCCEEDED(values->get_Length(&count)) &&
               count == 1;
    }));
    double percent = 0;
    ASSERT_EQ(scroll->get_CurrentVerticalScrollPercent(&percent), S_OK);
    EXPECT_NEAR(percent, 100., .01);

    ASSERT_TRUE(show(client, L"gallery.page.table", L"table.data"));
    auto table = client.find(L"table.data");
    auto grid = pattern<IUIAutomationGridPattern>(table.Get(), UIA_GridPatternId);
    auto columns = pattern<IUIAutomationTablePattern>(table.Get(), UIA_TablePatternId);
    ASSERT_TRUE(grid);
    ASSERT_TRUE(columns);
    int column_count = 0;
    ASSERT_EQ(grid->get_CurrentColumnCount(&column_count), S_OK);
    EXPECT_EQ(column_count, 2);
    ComPtr<IUIAutomationElement> cell;
    ASSERT_EQ(grid->GetItem(2, 1, cell.GetAddressOf()), S_OK);
    ASSERT_TRUE(cell);
    BSTR label = nullptr;
    ASSERT_EQ(cell->get_CurrentName(&label), S_OK);
    EXPECT_STREQ(label, L"Light");
    SysFreeString(label);
    auto cell_pattern = pattern<IUIAutomationTableItemPattern>(cell.Get(), UIA_TableItemPatternId);
    ASSERT_TRUE(cell_pattern);
    ComPtr<IUIAutomationElementArray> headers;
    ASSERT_EQ(cell_pattern->GetCurrentColumnHeaderItems(headers.GetAddressOf()), S_OK);
    ASSERT_TRUE(headers);
    int header_count = 0;
    ASSERT_EQ(headers->get_Length(&header_count), S_OK);
    EXPECT_EQ(header_count, 1);

    auto transform = pattern<IUIAutomationTransformPattern>(client.root(), UIA_TransformPatternId);
    auto native = pattern<IUIAutomationWindowPattern>(client.root(), UIA_WindowPatternId);
    ASSERT_TRUE(transform);
    ASSERT_TRUE(native);
    BOOL can_resize = FALSE;
    EXPECT_EQ(transform->get_CurrentCanResize(&can_resize), S_OK);
    EXPECT_TRUE(can_resize);
    ASSERT_EQ(transform->Resize(800, 640), S_OK);
    EXPECT_TRUE(eventually([&] {
        RECT bounds{};
        return GetWindowRect(window, &bounds) && bounds.right - bounds.left == 800 && bounds.bottom - bounds.top == 640;
    }));
}
} // namespace

TEST(UiAutomationDesktop, GalleryPatternsUseLiveControls) {
    tajs::platform::Window window(nullptr);
    // The test runner owns the message loop across consecutive fixtures.
    window.set_quit_on_destroy(false);
    tajs::ui::UiAutomation provider(window.handle());
    tajs::ui::Gallery      gallery;
    tajs::ui::register_gallery_examples(gallery, {});
    gallery.resize({700, 625}, window.dpi_scale());
    window.set_handler([&](UINT msg, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
        if (msg == WM_GETOBJECT) {
            return provider.object(wparam, lparam, gallery.tree());
        }
        if (msg == tajs::ui::UiAutomation::action_message) {
            provider.perform_pending(gallery.tree());
            provider.publish(gallery.tree());
            return 0;
        }
        return std::nullopt;
    });
    window.show(false);
    auto sample = std::async(std::launch::async, verify_gallery_patterns, window.handle());
    while (sample.wait_for(0ms) != std::future_status::ready && window.poll()) {
        tajs::platform::Window::wait_for_events(10);
    }
    sample.get();
    window.set_handler({});
}

TEST(UiAutomationDesktop, QueuedActionDoesNotInvokeReboundInspectorRow) {
    using namespace tajs::ui;
    tajs::platform::Window window(nullptr);
    window.set_quit_on_destroy(false);
    UiAutomation provider(window.handle());
    Tree         tree;
    int          original_invocations = 0;
    int          replacement_invocations = 0;
    auto const   bind_document = [&](char const* document_id, int& invocations) {
        Widget root;
        root.id = "workspace";
        root.role = Role::Window;
        root.label = L"Workspace";
        Widget document;
        document.id = document_id;
        document.role = Role::Group;
        document.label = L"Inspector";
        document.placement = {0, 0, 300, 120};
        Widget row;
        row.id = "inspector.references";
        row.role = Role::Button;
        row.label = L"Find references";
        row.placement = {10, 10, 180, 30};
        bind_button(row, [&invocations] { ++invocations; });
        document.add(std::move(row));
        root.add(std::move(document));
        tree.replace(std::move(root));
        tree.arrange({0, 0, 320, 160});
    };
    bind_document("inspector.original", original_invocations);
    int dispatched = 0;

    window.set_handler([&](UINT msg, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
        if (msg == WM_GETOBJECT) {
            return provider.object(wparam, lparam, tree);
        }
        if (msg == UiAutomation::action_message) {
            // Replace the tree before each queued invoke is executed. Only the first replacement changes the document.
            bind_document("inspector.replacement", replacement_invocations);
            provider.perform_pending(tree);
            ++dispatched;
            if (dispatched == 1)
                EXPECT_EQ(replacement_invocations, 0);
            provider.publish(tree);
            return 0;
        }
        return std::nullopt;
    });

    window.show(false);
    auto sample = std::async(std::launch::async, [&] {
        Client client(window.handle());
        ASSERT_NE(client.root(), nullptr);
        auto original = pattern<IUIAutomationInvokePattern>(client.find(L"inspector.references").Get(), UIA_InvokePatternId);
        ASSERT_TRUE(original);
        ASSERT_EQ(original->Invoke(), S_OK);
        ASSERT_TRUE(eventually([&] { return static_cast<bool>(client.find(L"inspector.replacement")); }));
        EXPECT_EQ(original->Invoke(), static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));

        auto replacement = pattern<IUIAutomationInvokePattern>(client.find(L"inspector.references").Get(), UIA_InvokePatternId);
        ASSERT_TRUE(replacement);
        EXPECT_EQ(replacement->Invoke(), S_OK);
    });
    while (sample.wait_for(0ms) != std::future_status::ready && window.poll()) {
        tajs::platform::Window::wait_for_events(10);
    }
    sample.get();
    static_cast<void>(window.poll());
    window.set_handler({});

    EXPECT_EQ(dispatched, 2);
    EXPECT_EQ(original_invocations, 0);
    EXPECT_EQ(replacement_invocations, 1);
}

TEST(UiAutomationDesktop, RangeFromPointAndTargetIdRebindRejectStaleAction) {
    using namespace tajs::ui;
    tajs::platform::Window window(nullptr);
    window.set_quit_on_destroy(false);
    UiAutomation provider(window.handle());
    Tree         tree;
    Controls     controls(tree, default_ui_style(), [](bool) {});
    int          first_invocations = 0, second_invocations = 0;
    std::wstring text = L"Alpha Beta Gamma";
    auto const   build = [&](std::string target_id, int& invocations) {
        Widget root;
        root.id = "workspace";
        root.role = Role::Window;
        root.label = L"Workspace";
        Widget field;
        field.id = "text.field";
        field.role = Role::TextField;
        field.label = L"Field";
        field.placement = {10, 10, 220, 28};
        controls.bind_text(field, text, [&](std::wstring next) { text = std::move(next); });
        root.add(std::move(field));
        Widget row;
        row.id = "recycled.row";
        row.target_id = std::move(target_id);
        row.role = Role::Button;
        row.label = L"Row action";
        row.placement = {10, 50, 180, 28};
        bind_button(row, [&invocations] { ++invocations; });
        root.add(std::move(row));
        tree.replace(std::move(root));
        tree.arrange({0, 0, 320, 140});
    };
    build("entity.first", first_invocations);

    window.set_handler([&](UINT msg, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
        if (msg == WM_GETOBJECT) {
            return provider.object(wparam, lparam, tree);
        }
        if (msg == UiAutomation::action_message) {
            build("entity.second", second_invocations);
            provider.perform_pending(tree);
            provider.publish(tree);
            return 0;
        }
        return std::nullopt;
    });
    window.show(false);
    auto sample = std::async(std::launch::async, [&] {
        Client client(window.handle());
        ASSERT_NE(client.root(), nullptr);
        auto field = client.find(L"text.field");
        ASSERT_TRUE(field);
        auto text_pattern = pattern<IUIAutomationTextPattern>(field.Get(), UIA_TextPatternId);
        ASSERT_TRUE(text_pattern);
        ComPtr<IUIAutomationTextRange> doc;
        ASSERT_EQ(text_pattern->get_DocumentRange(doc.GetAddressOf()), S_OK);
        SAFEARRAY* raw = nullptr;
        ASSERT_EQ(doc->GetBoundingRectangles(&raw), S_OK);
        std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> bounds(raw, &SafeArrayDestroy);
        auto const                                              rects = read_safe_array_doubles(bounds.get());
        ASSERT_EQ(rects.size(), 4U);
        POINT mid{static_cast<LONG>(std::lround(rects[0] + rects[2] * 0.5)), static_cast<LONG>(std::lround(rects[1] + rects[3] * 0.5))};
        ComPtr<IUIAutomationTextRange> hit;
        ASSERT_EQ(text_pattern->RangeFromPoint(mid, hit.GetAddressOf()), S_OK);
        ASSERT_TRUE(hit);

        // Stale invoke on a recycled row whose target_id changed under the same parent must not execute.
        auto row_invoke = pattern<IUIAutomationInvokePattern>(client.find(L"recycled.row").Get(), UIA_InvokePatternId);
        ASSERT_TRUE(row_invoke);
        ASSERT_EQ(row_invoke->Invoke(), S_OK);
        std::this_thread::sleep_for(60ms);
    });
    while (sample.wait_for(0ms) != std::future_status::ready && window.poll()) {
        tajs::platform::Window::wait_for_events(10);
    }
    sample.get();
    window.set_handler({});
    EXPECT_EQ(first_invocations, 0);
    EXPECT_EQ(second_invocations, 0);
}
