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

TEST(UiAutomationText, RangeBoundsFollowFieldFontSize) {
    using namespace tajs::ui;
    AutomationText const                       view{.text = L"Wide text",
                                                    .edit = {.interior = {10, 12, 280, 46}, .font_size = 27},
                                                    .visible = {0, 0, 300, 65},
                                                    .origin = {50, 80},
                                                    .dpi = 2};
    Microsoft::WRL::ComPtr<ITextRangeProvider> range;
    TextRangeSource source{.host = {}, .id = "test.field", .text = [&view] { return std::optional(view); }, .element = {}, .select = {}};
    ASSERT_EQ(make_text_range(std::move(source), 0, view.text.size(), range.GetAddressOf()), S_OK);
    SAFEARRAY* raw = nullptr;
    ASSERT_EQ(range->GetBoundingRectangles(&raw), S_OK);
    std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> bounds(raw, &SafeArrayDestroy);
    ASSERT_TRUE(bounds);
    LONG   width_index = 2;
    double width = 0;
    ASSERT_EQ(SafeArrayGetElement(bounds.get(), &width_index, &width), S_OK);
    auto const reference = TextLine(view.text, view.edit.interior.height, view.edit.font_size).selection(0, view.text.size());
    ASSERT_EQ(reference.size(), 1U);
    EXPECT_NEAR(width, reference.front().width * view.dpi, .01);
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
