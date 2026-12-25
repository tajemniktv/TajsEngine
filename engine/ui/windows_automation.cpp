#include "engine/ui/windows_automation.h"
#include "engine/ui/windows_text_range.h"
#include "engine/ui/text_layout.h"
#include "engine/core/log.h"

#include <oleauto.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <format>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <new>
#include <utility>

namespace tajs::ui {
namespace {
using ui::Action;
using ui::Role;
using ui::SemanticNode;
using Microsoft::WRL::ComPtr;

struct BindingNode {
    std::string id;
    std::string target_id;
    Role        role;
};
using Binding = std::vector<BindingNode>;

struct Snapshot {
    std::vector<SemanticNode>                         nodes;
    POINT                                             origin{};
    double                                            dpi_scale = 1.0;
    std::unordered_map<std::string_view, std::size_t> index;

    Snapshot() = default;
    explicit Snapshot(Tree const& tree) : nodes(tree.semantics()) {
        index.reserve(nodes.size());
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            index.try_emplace(nodes[i].id, i);
        }
    }
    Snapshot(Snapshot const&) = delete;
    Snapshot& operator=(Snapshot const&) = delete;

    [[nodiscard]] SemanticNode const* find(std::string_view const key) const {
        auto const element = index.find(key);
        return element == index.end() ? nullptr : &nodes[element->second];
    }

    [[nodiscard]] Binding binding(std::string_view id) const {
        Binding path;
        for (auto const* node = find(id); node && path.size() < nodes.size(); node = find(node->parent_id)) {
            path.push_back({node->id, node->target_id, node->role});
        }
        return path;
    }

    [[nodiscard]] SemanticNode const* bound_node(std::string_view id, Binding const& path) const {
        auto const* node = find(id);
        auto const* target = node;
        for (auto const& entry : path) {
            if (!node || node->id != entry.id || node->target_id != entry.target_id || node->role != entry.role) {
                return nullptr;
            }
            id = node->parent_id;
            node = find(id);
        }
        return id.empty() ? target : nullptr;
    }
};

std::shared_ptr<TextGeometrySnapshot const> snapshot_text_geometry(AutomationText const& view) {
    if (view.edit.geometry) {
        return view.edit.geometry;
    }
    auto const style = view.edit.style ? view.edit.style : resolve_text_style(TextRole::Control);
    auto const clip = view.edit.clipped.empty() ? view.visible : view.edit.clipped;
    return make_text_geometry_snapshot(view.text, view.text, 0, 0, 0, view.edit.interior, clip, view.edit.scroll, style, true);
}

bool supports(SemanticNode const& node, Action const action) { return std::ranges::find(node.actions, action) != node.actions.end(); }

CONTROLTYPEID control_type(Role const role) {
    switch (role) {
        case Role::Window:
            return UIA_WindowControlTypeId;
        case Role::Label:
            return UIA_TextControlTypeId;
        case Role::Button:
            return UIA_ButtonControlTypeId;
        case Role::Toggle:
            return UIA_CheckBoxControlTypeId;
        case Role::TextField:
            return UIA_EditControlTypeId;
        case Role::Slider:
            return UIA_SliderControlTypeId;
        case Role::Image:
            return UIA_ImageControlTypeId;
        case Role::Tree:
            return UIA_TreeControlTypeId;
        case Role::TreeItem:
            return UIA_TreeItemControlTypeId;
        case Role::Grid:
            return UIA_ListControlTypeId;
        case Role::GridItem:
            return UIA_ListItemControlTypeId;
        case Role::TabList:
            return UIA_TabControlTypeId;
        case Role::Tab:
            return UIA_TabItemControlTypeId;
        case Role::Menu:
            return UIA_MenuControlTypeId;
        case Role::MenuItem:
            return UIA_MenuItemControlTypeId;
        case Role::ScrollBar:
            return UIA_ScrollBarControlTypeId;
        case Role::Splitter:
            return UIA_SeparatorControlTypeId;
        case Role::List:
            return UIA_ListControlTypeId;
        case Role::ListItem:
            return UIA_ListItemControlTypeId;
        case Role::Table:
            return UIA_DataGridControlTypeId;
        case Role::Row:
            return UIA_DataItemControlTypeId;
        case Role::Cell:
            return UIA_TextControlTypeId;
        case Role::Header:
            return UIA_HeaderItemControlTypeId;
        case Role::Dialog:
            return UIA_PaneControlTypeId;
        default:
            return UIA_GroupControlTypeId;
    }
}

BSTR bstr(std::wstring_view const value) {
    if (value.size() > std::numeric_limits<UINT>::max()) {
        return nullptr;
    }
    return SysAllocStringLen(value.data(), static_cast<UINT>(value.size()));
}

HRESULT automation_id(std::string_view const utf8, BSTR& result) {
    result = nullptr;
    if (utf8.empty()) {
        result = bstr({});
        return result != nullptr ? S_OK : E_OUTOFMEMORY;
    }
    if (utf8.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return E_INVALIDARG;
    }
    auto const     bytes = static_cast<int>(utf8.size());
    constexpr UINT code_page{CP_UTF8};
    int const      length = MultiByteToWideChar(code_page, 0U, utf8.data(), bytes, nullptr, 0);
    if (length == 0) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    auto* value = SysAllocStringLen(nullptr, static_cast<UINT>(length));
    if (value == nullptr) {
        return E_OUTOFMEMORY;
    }
    if (MultiByteToWideChar(code_page, 0U, utf8.data(), bytes, value, length) == 0) {
        HRESULT const error = HRESULT_FROM_WIN32(GetLastError());
        SysFreeString(value);
        return error;
    }
    result = value;
    return S_OK;
}
}

struct UiAutomation::State {
    struct Pending {
        std::string               id;
        Binding                   binding;
        Action                    action;
        std::wstring              value;
        std::function<void(HWND)> window_action{};
    };

    explicit State(HWND handle) : window(handle) {}
    std::mutex                      mutex;
    std::atomic<HWND>               window;
    bool                            requested = false;
    std::shared_ptr<Snapshot const> tree = std::make_shared<Snapshot>();
    std::vector<Pending>            pending;

    std::shared_ptr<Snapshot const> snapshot() {
        auto const lock = std::scoped_lock(mutex);
        return tree;
    }

    HRESULT post(std::string const& id, Binding const& binding, Action const action, std::wstring_view const value = {}) noexcept try {
        auto const  lock = std::scoped_lock(mutex);
        auto const* node = tree->bound_node(id, binding);
        auto const  hwnd = window.load();
        if (hwnd == nullptr || node == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        if (!node->enabled) {
            return static_cast<HRESULT>(UIA_E_ELEMENTNOTENABLED);
        }
        if (!supports(*node, action)) {
            return UIA_E_NOTSUPPORTED;
        }
        pending.push_back({.id = id, .binding = binding, .action = action, .value = std::wstring(value)});
        if (PostMessageW(hwnd, action_message, 0U, 0) == FALSE) {
            pending.pop_back();
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        return S_OK;
    } catch (std::bad_alloc const&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
    HRESULT post_window(std::function<void(HWND)> action) noexcept try {
        auto const lock = std::scoped_lock(mutex);
        auto const hwnd = window.load();
        if (!hwnd) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        if (!IsWindowEnabled(hwnd)) {
            return UIA_E_ELEMENTNOTENABLED;
        }
        pending.push_back({.id = {}, .binding = {}, .action = Action::Activate, .value = {}, .window_action = std::move(action)});
        if (!PostMessageW(hwnd, action_message, 0, 0)) {
            pending.pop_back();
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        return S_OK;
    } catch (std::bad_alloc const&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
};

namespace {
class Provider final : public IRawElementProviderSimple,
                       public IRawElementProviderFragment,
                       public IRawElementProviderFragmentRoot,
                       public IInvokeProvider,
                       public IValueProvider,
                       public IToggleProvider,
                       public IExpandCollapseProvider,
                       public IRangeValueProvider,
                       public ISelectionProvider,
                       public ISelectionItemProvider,
                       public IScrollProvider,
                       public IScrollItemProvider,
                       public IGridProvider,
                       public IGridItemProvider,
                       public ITableProvider,
                       public ITableItemProvider,
                       public ITextProvider2,
                       public IWindowProvider,
                       public ITransformProvider {
public:
    template <typename Interface>
    static HRESULT create(std::shared_ptr<UiAutomation::State> const& state, Snapshot const& snapshot, std::string_view const id,
                          Interface** result) noexcept {
        *result = nullptr;
        try {
            *result = new Provider(state, id, snapshot.binding(id));
            return S_OK;
        } catch (std::bad_alloc const&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (result == nullptr) {
            return E_POINTER;
        }
        *result = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IRawElementProviderSimple)) {
            *result = static_cast<IRawElementProviderSimple*>(this);
        } else if (iid == __uuidof(IRawElementProviderFragment)) {
            *result = static_cast<IRawElementProviderFragment*>(this);
        } else if (iid == __uuidof(IRawElementProviderFragmentRoot) && id_.empty()) {
            *result = static_cast<IRawElementProviderFragmentRoot*>(this);
        } else if (iid == __uuidof(IInvokeProvider)) {
            *result = static_cast<IInvokeProvider*>(this);
        } else if (iid == __uuidof(IValueProvider)) {
            *result = static_cast<IValueProvider*>(this);
        } else if (iid == __uuidof(IToggleProvider)) {
            *result = static_cast<IToggleProvider*>(this);
        } else if (iid == __uuidof(IExpandCollapseProvider)) {
            *result = static_cast<IExpandCollapseProvider*>(this);
        } else if (iid == __uuidof(IRangeValueProvider)) {
            *result = static_cast<IRangeValueProvider*>(this);
        } else if (iid == __uuidof(ISelectionProvider)) {
            *result = static_cast<ISelectionProvider*>(this);
        } else if (iid == __uuidof(ISelectionItemProvider)) {
            *result = static_cast<ISelectionItemProvider*>(this);
        } else if (iid == __uuidof(IScrollProvider)) {
            *result = static_cast<IScrollProvider*>(this);
        } else if (iid == __uuidof(IScrollItemProvider)) {
            *result = static_cast<IScrollItemProvider*>(this);
        } else if (iid == __uuidof(IGridProvider)) {
            *result = static_cast<IGridProvider*>(this);
        } else if (iid == __uuidof(IGridItemProvider)) {
            *result = static_cast<IGridItemProvider*>(this);
        } else if (iid == __uuidof(ITableProvider)) {
            *result = static_cast<ITableProvider*>(this);
        } else if (iid == __uuidof(ITableItemProvider)) {
            *result = static_cast<ITableItemProvider*>(this);
        } else if (iid == __uuidof(ITextProvider)) {
            *result = static_cast<ITextProvider*>(this);
        } else if (iid == __uuidof(ITextProvider2)) {
            *result = static_cast<ITextProvider2*>(this);
        } else if (iid == __uuidof(IWindowProvider)) {
            *result = static_cast<IWindowProvider*>(this);
        } else if (iid == __uuidof(ITransformProvider)) {
            *result = static_cast<ITransformProvider*>(this);
        } else {
            return E_NOINTERFACE;
        }
        static_cast<void>(AddRef());
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

    ULONG STDMETHODCALLTYPE Release() override {
        auto const remaining = --references_;
        if (remaining == 0U) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* result) override {
        *result = ProviderOptions_ServerSideProvider;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** result) override {
        *result = nullptr;
        if (!id_.empty()) {
            return S_OK;
        }
        auto const hwnd = state_->window.load();
        return hwnd != nullptr ? UiaHostProviderFromHwnd(hwnd, result) : UIA_E_ELEMENTNOTAVAILABLE;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID const pattern, IUnknown** result) override {
        *result = nullptr;
        auto const  tree = state_->snapshot();
        auto const* node = element(*tree);
        if (node == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const& state = node->capabilities;
        if (pattern == UIA_InvokePatternId && supports(*node, Action::Activate)) {
            *result = static_cast<IInvokeProvider*>(this);
        } else if (pattern == UIA_ValuePatternId && (state.text || supports(*node, Action::SetValue))) {
            *result = static_cast<IValueProvider*>(this);
        } else if (pattern == UIA_TogglePatternId && (state.toggle.has_value())) {
            *result = static_cast<IToggleProvider*>(this);
        } else if (pattern == UIA_ExpandCollapsePatternId && (state.expansion.has_value())) {
            *result = static_cast<IExpandCollapseProvider*>(this);
        } else if (pattern == UIA_RangeValuePatternId && (state.range.has_value())) {
            *result = static_cast<IRangeValueProvider*>(this);
        } else if (pattern == UIA_SelectionPatternId && (state.selection.has_value())) {
            *result = static_cast<ISelectionProvider*>(this);
        } else if (pattern == UIA_SelectionItemPatternId && (state.item.has_value())) {
            *result = static_cast<ISelectionItemProvider*>(this);
        } else if (pattern == UIA_ScrollPatternId && (state.scroll.has_value())) {
            *result = static_cast<IScrollProvider*>(this);
        } else if (pattern == UIA_ScrollItemPatternId && (supports(*node, Action::ScrollIntoView))) {
            *result = static_cast<IScrollItemProvider*>(this);
        } else if (pattern == UIA_GridPatternId && (state.grid.has_value())) {
            *result = static_cast<IGridProvider*>(this);
        } else if (pattern == UIA_GridItemPatternId && (state.cell.has_value())) {
            *result = static_cast<IGridItemProvider*>(this);
        } else if (pattern == UIA_TablePatternId && (state.grid && !state.grid->column_headers.empty())) {
            *result = static_cast<ITableProvider*>(this);
        } else if (pattern == UIA_TableItemPatternId && (state.cell && node->role == Role::Cell)) {
            *result = static_cast<ITableItemProvider*>(this);
        } else if (pattern == UIA_TextPatternId && (state.text.has_value())) {
            *result = static_cast<ITextProvider*>(this);
        } else if (pattern == UIA_TextPattern2Id && (state.text.has_value())) {
            *result = static_cast<ITextProvider2*>(this);
        } else if (pattern == UIA_WindowPatternId && (id_.empty())) {
            *result = static_cast<IWindowProvider*>(this);
        } else if (pattern == UIA_TransformPatternId && (id_.empty())) {
            *result = static_cast<ITransformProvider*>(this);
        }
        if (*result != nullptr) {
            static_cast<void>(AddRef());
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID const property, VARIANT* result) override {
        VariantInit(result);
        auto const  tree = state_->snapshot();
        auto const* node = element(*tree);
        if (node == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const boolean = [&](bool const value) {
            result->vt = static_cast<VARTYPE>(VT_BOOL);
            result->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
        };
        switch (property) {
            case UIA_NamePropertyId: {
                auto* name = bstr(node->id.starts_with("title.") && !node->value.empty() ? node->value : node->label);
                if (name == nullptr) {
                    return E_OUTOFMEMORY;
                }
                result->vt = static_cast<VARTYPE>(VT_BSTR);
                result->bstrVal = name;
                return S_OK;
            }
            case UIA_AutomationIdPropertyId: {
                BSTR id = nullptr;
                if (auto const status = automation_id(node->id, id); FAILED(status)) {
                    return status;
                }
                result->vt = static_cast<VARTYPE>(VT_BSTR);
                result->bstrVal = id;
                return S_OK;
            }
            case UIA_ControlTypePropertyId:
                result->vt = static_cast<VARTYPE>(VT_I4);
                result->lVal = control_type(node->role);
                break;
            case UIA_HelpTextPropertyId:
                result->vt = VT_BSTR;
                result->bstrVal = bstr(node->capabilities.help);
                return result->bstrVal ? S_OK : E_OUTOFMEMORY;
            case UIA_IsEnabledPropertyId:
                boolean(node->enabled);
                break;
            case UIA_HasKeyboardFocusPropertyId:
                boolean(node->focused);
                break;
            case UIA_IsKeyboardFocusablePropertyId:
                boolean(supports(*node, Action::Focus));
                break;
            case UIA_IsOffscreenPropertyId:
                boolean(node->bounds.empty());
                break;
            case UIA_IsControlElementPropertyId:
            case UIA_IsContentElementPropertyId:
                boolean(true);
                break;
            default:
                break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection const direction, IRawElementProviderFragment** result) override {
        *result = nullptr;
        auto const  tree = state_->snapshot();
        auto const* node = element(*tree);
        if (node == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        SemanticNode const* target = nullptr;
        if (direction == NavigateDirection_Parent && !id_.empty()) {
            target = tree->find(node->parent_id);
        } else if (direction == NavigateDirection_FirstChild || direction == NavigateDirection_LastChild) {
            for (auto const& child : tree->nodes) {
                if (child.parent_id != node->id) {
                    continue;
                }
                target = &child;
                if (direction == NavigateDirection_FirstChild) {
                    break;
                }
            }
        } else if (!id_.empty()) {
            SemanticNode const* previous = nullptr;
            bool                seen = false;
            for (auto const& sibling : tree->nodes) {
                if (sibling.parent_id != node->parent_id) {
                    continue;
                }
                if (sibling.id == node->id) {
                    if (direction == NavigateDirection_PreviousSibling) {
                        target = previous;
                        break;
                    }
                    seen = true;
                } else if (seen && direction == NavigateDirection_NextSibling) {
                    target = &sibling;
                    break;
                }
                previous = &sibling;
            }
        }
        if (target != nullptr) {
            return fragment(*tree, *target, result);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** result) override {
        *result = nullptr;
        if (id_.empty()) {
            return S_OK;
        }
        std::uint64_t id = 14695981039346656037ULL;
        for (auto const& entry : binding_) {
            for (char const ch : entry.id) {
                id = (id ^ static_cast<unsigned char>(ch)) * 1099511628211ULL;
            }
            for (char const ch : entry.target_id) {
                id = (id ^ static_cast<unsigned char>(ch)) * 1099511628211ULL;
            }
            id = (id ^ static_cast<unsigned>(entry.role)) * 1099511628211ULL;
            id = (id ^ entry.id.size()) * 1099511628211ULL;
        }
        constexpr ULONG                         runtime_id_size = 3UL;
        std::array<LONG, runtime_id_size> const values{UiaAppendRuntimeId, std::bit_cast<LONG>(static_cast<std::uint32_t>(id >> 32)),
                                                       std::bit_cast<LONG>(static_cast<std::uint32_t>(id))};
        constexpr VARTYPE                       runtime_id_type{VT_I4};
        std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> array(SafeArrayCreateVector(runtime_id_type, 0L, runtime_id_size),
                                                                      SafeArrayDestroy);
        if (!array) {
            return E_OUTOFMEMORY;
        }
        LONG index = 0L;
        for (auto value : values) {
            if (auto const status = SafeArrayPutElement(array.get(), &index, &value); FAILED(status)) {
                return status;
            }
            ++index;
        }
        *result = array.release();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* result) override {
        auto const  tree = state_->snapshot();
        auto const* node = element(*tree);
        if (node == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const [x, y, width, height] = node->bounds;
        auto const s = tree->dpi_scale;
        *result = {.left = static_cast<double>(tree->origin.x) + x * s,
                   .top = static_cast<double>(tree->origin.y) + y * s,
                   .width = width * s,
                   .height = height * s};
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** result) override {
        *result = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFocus() override { return post(Action::Focus); }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** result) override {
        if (state_->window.load() == nullptr) {
            *result = nullptr;
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        return create(state_, *state_->snapshot(), {}, result);
    }

    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double const x, double const y, IRawElementProviderFragment** result) override {
        *result = nullptr;
        if (state_->window.load() == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const tree = state_->snapshot();
        auto const local_x = (x - static_cast<double>(tree->origin.x)) / tree->dpi_scale;
        auto const local_y = (y - static_cast<double>(tree->origin.y)) / tree->dpi_scale;
        if (constexpr auto coordinate_limit = static_cast<double>(std::numeric_limits<float>::max());
            !(std::abs(local_x) <= coordinate_limit && std::abs(local_y) <= coordinate_limit)) {
            return S_OK;
        }
        ui::Point const location{.x = static_cast<float>(local_x), .y = static_cast<float>(local_y)};
        for (auto it = tree->nodes.rbegin(); it != tree->nodes.rend(); ++it) {
            if (it->bounds.contains(location)) {
                return fragment(*tree, *it, result);
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** result) override {
        *result = nullptr;
        if (state_->window.load() == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const tree = state_->snapshot();
        if (auto const focus = std::ranges::find(tree->nodes, true, &SemanticNode::focused); focus != tree->nodes.end()) {
            return fragment(*tree, *focus, result);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Invoke() override { return post(Action::Activate); }

    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR value) override { return value != nullptr ? post(Action::SetValue, value) : E_INVALIDARG; }

    HRESULT STDMETHODCALLTYPE get_Value(BSTR* result) override {
        auto const  tree = state_->snapshot();
        auto const* node = element(*tree);
        if (node == nullptr) {
            *result = nullptr;
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        *result = bstr(node->value);
        return *result != nullptr ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* result) override {
        auto const  tree = state_->snapshot();
        auto const* node = element(*tree);
        if (node == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        *result = node->capabilities.range ? node->capabilities.range->read_only : !supports(*node, Action::SetValue);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Toggle() override { return post(Action::Toggle); }
    HRESULT STDMETHODCALLTYPE Expand() override { return post(Action::Expand); }
    HRESULT STDMETHODCALLTYPE Collapse() override { return post(Action::Collapse); }
    HRESULT STDMETHODCALLTYPE get_ToggleState(::ToggleState* result) override {
        return capability(&Semantics::toggle, [&](Snapshot const&, auto const& state) {
            *result = state == ui::ToggleState::Mixed ? ToggleState_Indeterminate
                      : state == ui::ToggleState::On  ? ToggleState_On
                                                      : ToggleState_Off;
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE get_ExpandCollapseState(ExpandCollapseState* result) override {
        return capability(&Semantics::expansion, [&](Snapshot const&, auto const& state) {
            *result = state == ExpansionState::Expanded    ? ExpandCollapseState_Expanded
                      : state == ExpansionState::Collapsed ? ExpandCollapseState_Collapsed
                                                           : ExpandCollapseState_LeafNode;
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE SetValue(double value) override {
        return capability(&Semantics::range, [&](Snapshot const&, RangeSemantics const& range) -> HRESULT {
            if (!std::isfinite(value) || value < range.minimum || value > range.maximum) {
                return E_INVALIDARG;
            }
            return range.read_only ? UIA_E_NOTSUPPORTED : post(Action::SetValue, std::format(L"{:.17g}", value));
        });
    }
    HRESULT STDMETHODCALLTYPE get_Value(double* result) override { return range_value(&RangeSemantics::value, result); }
    HRESULT STDMETHODCALLTYPE get_Minimum(double* result) override { return range_value(&RangeSemantics::minimum, result); }
    HRESULT STDMETHODCALLTYPE get_Maximum(double* result) override { return range_value(&RangeSemantics::maximum, result); }
    HRESULT STDMETHODCALLTYPE get_SmallChange(double* result) override { return range_value(&RangeSemantics::small_change, result); }
    HRESULT STDMETHODCALLTYPE get_LargeChange(double* result) override { return range_value(&RangeSemantics::large_change, result); }

    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY** result) override {
        *result = nullptr;
        auto const  tree = state_->snapshot();
        auto const* node = element(*tree);
        if (!node) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        if (node->capabilities.selection) {
            return elements(*tree, node->capabilities.selection->selected, result);
        }
        if (node->capabilities.text) {
            auto const& text = *node->capabilities.text;
            return text_ranges(std::min(text.anchor, text.caret), std::max(text.anchor, text.caret), result);
        }
        return UIA_E_NOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE get_CanSelectMultiple(BOOL* result) override { return selection_flag(&SelectionSemantics::multiple, result); }
    HRESULT STDMETHODCALLTYPE get_IsSelectionRequired(BOOL* result) override {
        return selection_flag(&SelectionSemantics::required, result);
    }
    HRESULT STDMETHODCALLTYPE Select() override { return post(Action::Select); }
    HRESULT STDMETHODCALLTYPE AddToSelection() override { return post(Action::AddToSelection); }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override { return post(Action::RemoveFromSelection); }
    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* result) override {
        return capability(&Semantics::item, [&](Snapshot const&, ItemSemantics const& item) {
            *result = item.selected;
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple** result) override {
        *result = nullptr;
        return capability(&Semantics::item,
                          [&](Snapshot const& tree, ItemSemantics const& item) { return simple(tree, item.container, result); });
    }

    HRESULT STDMETHODCALLTYPE Scroll(ScrollAmount horizontal, ScrollAmount vertical) override {
        return capability(&Semantics::scroll, [&](Snapshot const&, ScrollSemantics const& scroll) {
            auto const delta = [](ScrollAmount amount, ScrollAxis const& axis) -> std::optional<float> {
                if (amount == ScrollAmount_NoAmount) {
                    return 0.F;
                }
                if (!scrollable(axis)) {
                    return std::nullopt;
                }
                switch (amount) {
                    case ScrollAmount_SmallIncrement:
                        return 42.F;
                    case ScrollAmount_SmallDecrement:
                        return -42.F;
                    case ScrollAmount_LargeIncrement:
                        return axis.viewport;
                    case ScrollAmount_LargeDecrement:
                        return -axis.viewport;
                    default:
                        return std::nullopt;
                }
            };
            auto const x = delta(horizontal, scroll.horizontal);
            auto const y = delta(vertical, scroll.vertical);
            return x && y ? post(Action::Scroll, std::format(L"{} {}", *x, *y)) : UIA_E_INVALIDOPERATION;
        });
    }

    HRESULT STDMETHODCALLTYPE SetScrollPercent(double horizontal, double vertical) override {
        return capability(&Semantics::scroll, [&](Snapshot const&, ScrollSemantics const& scroll) {
            auto const valid = [](double value, ScrollAxis const& axis) {
                return value == -1. || (value >= 0. && value <= 100. && scrollable(axis));
            };
            return valid(horizontal, scroll.horizontal) && valid(vertical, scroll.vertical)
                       ? post(Action::SetScrollPercent, std::format(L"{} {}", horizontal, vertical))
                       : E_INVALIDARG;
        });
    }

    HRESULT STDMETHODCALLTYPE get_HorizontalScrollPercent(double* result) override { return scroll_percent(true, result); }
    HRESULT STDMETHODCALLTYPE get_VerticalScrollPercent(double* result) override { return scroll_percent(false, result); }
    HRESULT STDMETHODCALLTYPE get_HorizontalViewSize(double* result) override { return view_percent(true, result); }
    HRESULT STDMETHODCALLTYPE get_VerticalViewSize(double* result) override { return view_percent(false, result); }
    HRESULT STDMETHODCALLTYPE get_HorizontallyScrollable(BOOL* result) override { return can_scroll(true, result); }
    HRESULT STDMETHODCALLTYPE get_VerticallyScrollable(BOOL* result) override { return can_scroll(false, result); }
    HRESULT STDMETHODCALLTYPE ScrollIntoView() override { return post(Action::ScrollIntoView); }

    HRESULT STDMETHODCALLTYPE GetItem(int row, int column, IRawElementProviderSimple** result) override {
        *result = nullptr;
        return capability(&Semantics::grid, [&](Snapshot const& tree, GridSemantics const& grid) -> HRESULT {
            if (row < 0 || column < 0 || row >= grid.rows || column >= grid.columns) {
                return E_INVALIDARG;
            }
            auto const found = std::ranges::find_if(tree.nodes, [&](SemanticNode const& item) {
                auto const& cell = item.capabilities.cell;
                return cell && cell->grid == id_ && cell->row == row && cell->column == column;
            });
            return found == tree.nodes.end() ? UIA_E_ELEMENTNOTAVAILABLE : simple(tree, found->id, result);
        });
    }
    HRESULT STDMETHODCALLTYPE get_RowCount(int* result) override { return grid_value(&GridSemantics::rows, result); }
    HRESULT STDMETHODCALLTYPE get_ColumnCount(int* result) override { return grid_value(&GridSemantics::columns, result); }
    HRESULT STDMETHODCALLTYPE get_Row(int* result) override { return cell_value(&CellSemantics::row, result); }
    HRESULT STDMETHODCALLTYPE get_Column(int* result) override { return cell_value(&CellSemantics::column, result); }
    HRESULT STDMETHODCALLTYPE get_RowSpan(int* result) override {
        *result = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_ColumnSpan(int* result) override {
        *result = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_ContainingGrid(IRawElementProviderSimple** result) override {
        *result = nullptr;
        return capability(&Semantics::cell,
                          [&](Snapshot const& tree, CellSemantics const& item) { return simple(tree, item.grid, result); });
    }
    HRESULT STDMETHODCALLTYPE GetRowHeaders(SAFEARRAY** result) override { return headers(&GridSemantics::row_headers, result); }
    HRESULT STDMETHODCALLTYPE GetColumnHeaders(SAFEARRAY** result) override { return headers(&GridSemantics::column_headers, result); }
    HRESULT STDMETHODCALLTYPE get_RowOrColumnMajor(RowOrColumnMajor* result) override {
        *result = RowOrColumnMajor_RowMajor;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRowHeaderItems(SAFEARRAY** result) override { return cell_headers(true, result); }
    HRESULT STDMETHODCALLTYPE GetColumnHeaderItems(SAFEARRAY** result) override { return cell_headers(false, result); }

    HRESULT STDMETHODCALLTYPE get_DocumentRange(ITextRangeProvider** result) override {
        *result = nullptr;
        auto const text = text_source();
        auto const view = text.text();
        return view ? make_text_range(text, 0, view->text.size(), result) : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE GetVisibleRanges(SAFEARRAY** result) override {
        *result = nullptr;
        auto const text = text_source();
        auto const view = text.text();
        if (!view) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const  geometry = snapshot_text_geometry(*view);
        auto const& area = geometry->interior;
        auto const  clip = intersect(intersect(view->visible, area), geometry->clipped.empty() ? view->visible : geometry->clipped);
        if (clip.empty()) {
            return automation_array({}, result);
        }
        if (geometry->fragments.empty()) {
            if (view->text.empty()) {
                return text_ranges(0, 0, result);
            }
            return automation_array({}, result);
        }
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        for (auto const& frag : geometry->fragments) {
            core::Rect client_dip{.x = area.x + frag.local.x - geometry->scroll,
                                  .y = area.y + frag.local.y,
                                  .width = frag.local.width,
                                  .height = frag.local.height};
            if (!intersect(client_dip, clip).empty() && frag.logical_last > frag.logical_first) {
                spans.emplace_back(frag.logical_first, frag.logical_last);
            }
        }
        if (spans.empty()) {
            return automation_array({}, result);
        }
        std::ranges::sort(spans);
        std::vector<std::pair<std::size_t, std::size_t>> coalesced;
        for (auto const& span : spans) {
            if (!coalesced.empty() && span.first <= coalesced.back().second) {
                coalesced.back().second = std::max(coalesced.back().second, span.second);
            } else {
                coalesced.push_back(span);
            }
        }
        std::vector<ComPtr<ITextRangeProvider>> owned;
        std::vector<IUnknown*>                  raw;
        owned.reserve(coalesced.size());
        raw.reserve(coalesced.size());
        for (auto const& [begin, end] : coalesced) {
            ComPtr<ITextRangeProvider> range;
            if (auto const hr = make_text_range(text, begin, end, range.GetAddressOf()); FAILED(hr)) {
                return hr;
            }
            raw.push_back(range.Get());
            owned.push_back(std::move(range));
        }
        return automation_array(raw, result);
    }
    HRESULT STDMETHODCALLTYPE RangeFromChild(IRawElementProviderSimple*, ITextRangeProvider** result) override {
        *result = nullptr;
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE RangeFromAnnotation(IRawElementProviderSimple*, ITextRangeProvider** result) override {
        *result = nullptr;
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE RangeFromPoint(UiaPoint point, ITextRangeProvider** result) override {
        *result = nullptr;
        auto const text = text_source();
        auto const view = text.text();
        if (!view || view->dpi <= 0.0 || !std::isfinite(view->dpi)) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const   geometry = snapshot_text_geometry(*view);
        auto const&  area = geometry->interior;
        double const local_x = (point.x - static_cast<double>(view->origin.x)) / view->dpi - static_cast<double>(area.x) +
                               static_cast<double>(geometry->scroll);
        if (geometry->fragments.empty()) {
            return make_text_range(text, 0, 0, result);
        }
        TextVisualFragment const* best = nullptr;
        double                    best_distance = std::numeric_limits<double>::infinity();
        for (auto const& frag : geometry->fragments) {
            double const left = frag.local.x;
            double const right = frag.local.right();
            double const dist = local_x < left ? left - local_x : (local_x > right ? local_x - right : 0.0);
            if (!best || dist < best_distance) {
                best = &frag;
                best_distance = dist;
                if (dist == 0.0) {
                    break;
                }
            }
        }
        if (!best) {
            return make_text_range(text, 0, 0, result);
        }
        bool const in_preedit = geometry->preedit_length > 0ULL && best->display_first >= geometry->replace_first &&
                                best->display_last <= geometry->replace_first + geometry->preedit_length;
        if (in_preedit) {
            return make_text_range(text, geometry->replace_first, geometry->replace_last, result);
        }
        double const mid = static_cast<double>(best->local.x) + static_cast<double>(best->local.width) * 0.5;
        bool const   trailing = best->rtl ? (local_x < mid) : (local_x >= mid);
        auto const   at = clamp_utf16_boundary(view->text, trailing ? best->logical_last : best->logical_first);
        return make_text_range(text, at, at, result);
    }
    HRESULT STDMETHODCALLTYPE GetCaretRange(BOOL* active, ITextRangeProvider** result) override {
        *result = nullptr;
        *active = FALSE;
        auto const text = text_source();
        auto const view = text.text();
        if (!view) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        *active = view->focused;
        return make_text_range(text, view->edit.caret, view->edit.caret, result);
    }
    HRESULT STDMETHODCALLTYPE get_SupportedTextSelection(SupportedTextSelection* result) override {
        *result = SupportedTextSelection_Single;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Close() override {
        return native_action([](HWND window) { PostMessageW(window, WM_CLOSE, 0, 0); });
    }
    HRESULT STDMETHODCALLTYPE SetVisualState(WindowVisualState state) override {
        WPARAM command = SC_RESTORE;
        if (state == WindowVisualState_Maximized) {
            command = SC_MAXIMIZE;
        } else if (state == WindowVisualState_Minimized) {
            command = SC_MINIMIZE;
        } else if (state != WindowVisualState_Normal) {
            return E_INVALIDARG;
        }
        return native_action([command](HWND window) { PostMessageW(window, WM_SYSCOMMAND, command, 0); });
    }
    HRESULT STDMETHODCALLTYPE WaitForInputIdle(int milliseconds, BOOL* result) override {
        *result = FALSE;
        if (milliseconds < 0) {
            return E_INVALIDARG;
        }
        return native_window([&](HWND window) {
            DWORD_PTR unused = 0;
            *result =
                SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, static_cast<UINT>(milliseconds), &unused) != 0;
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE get_CanMaximize(BOOL* result) override { return style_flag(GWL_STYLE, WS_MAXIMIZEBOX, result); }
    HRESULT STDMETHODCALLTYPE get_CanMinimize(BOOL* result) override { return style_flag(GWL_STYLE, WS_MINIMIZEBOX, result); }
    HRESULT STDMETHODCALLTYPE get_IsTopmost(BOOL* result) override { return style_flag(GWL_EXSTYLE, WS_EX_TOPMOST, result); }
    HRESULT STDMETHODCALLTYPE get_IsModal(BOOL* result) override {
        return native_window([&](HWND window) {
            auto const owner = GetWindow(window, GW_OWNER);
            *result = owner && !IsWindowEnabled(owner);
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE get_WindowVisualState(WindowVisualState* result) override {
        return native_window([&](HWND window) {
            *result = IsIconic(window)   ? WindowVisualState_Minimized
                      : IsZoomed(window) ? WindowVisualState_Maximized
                                         : WindowVisualState_Normal;
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE get_WindowInteractionState(WindowInteractionState* result) override {
        return native_window([&](HWND window) {
            *result =
                !IsWindowEnabled(window) ? WindowInteractionState_BlockedByModalWindow : WindowInteractionState_ReadyForUserInteraction;
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE Move(double x, double y) override {
        if (!native_coordinate(x) || !native_coordinate(y)) {
            return E_INVALIDARG;
        }
        return native_action([x, y](HWND window) {
            if (!IsZoomed(window) && !IsIconic(window)) {
                SetWindowPos(window, nullptr, static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)), 0, 0,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE);
            }
        });
    }
    HRESULT STDMETHODCALLTYPE Resize(double width, double height) override {
        if (!native_coordinate(width) || !native_coordinate(height) || width <= 0. || height <= 0.) {
            return E_INVALIDARG;
        }
        return native_action([width, height](HWND window) {
            if (!IsZoomed(window) && !IsIconic(window) && (GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME)) {
                MINMAXINFO limits{};
                SendMessageW(window, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
                auto constrain = [](double value, LONG minimum, LONG maximum) {
                    return static_cast<int>(std::clamp(std::lround(value), minimum, maximum > minimum ? maximum : LONG_MAX));
                };
                SetWindowPos(window, nullptr, 0, 0, constrain(width, limits.ptMinTrackSize.x, limits.ptMaxTrackSize.x),
                             constrain(height, limits.ptMinTrackSize.y, limits.ptMaxTrackSize.y),
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
            }
        });
    }
    HRESULT STDMETHODCALLTYPE Rotate(double) override { return UIA_E_NOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE get_CanMove(BOOL* result) override {
        return native_window([&](HWND window) {
            *result = !IsZoomed(window) && !IsIconic(window) && IsWindowEnabled(window);
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE get_CanResize(BOOL* result) override {
        return native_window([&](HWND window) {
            *result =
                !IsZoomed(window) && !IsIconic(window) && IsWindowEnabled(window) && (GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME);
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE get_CanRotate(BOOL* result) override {
        *result = FALSE;
        return S_OK;
    }

private:
    template <class Value, class Read> HRESULT capability(std::optional<Value> Semantics::* member, Read read) const noexcept try {
        auto const  snapshot = state_->snapshot();
        auto const* node = element(*snapshot);
        if (!node) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        auto const& value = node->capabilities.*member;
        return value ? read(*snapshot, *value) : UIA_E_NOTSUPPORTED;
    } catch (std::bad_alloc const&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }

    HRESULT simple(Snapshot const& tree, std::string_view id, IRawElementProviderSimple** result) const {
        *result = nullptr;
        if (auto const* node = tree.find(id)) {
            return create(state_, tree, node == &tree.nodes.front() ? std::string_view{} : id, result);
        }
        return UIA_E_ELEMENTNOTAVAILABLE;
    }

    HRESULT elements(Snapshot const& tree, std::span<std::string const> ids, SAFEARRAY** result) const {
        std::vector<ComPtr<IRawElementProviderSimple>> providers;
        std::vector<IUnknown*>                         entries;
        for (auto const& id : ids) {
            ComPtr<IRawElementProviderSimple> provider;
            auto const                        status = simple(tree, id, provider.GetAddressOf());
            if (SUCCEEDED(status)) {
                entries.push_back(provider.Get());
                providers.push_back(std::move(provider));
            } else if (status != static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE)) {
                return status;
            }
        }
        return automation_array(entries, result);
    }

    HRESULT range_value(double RangeSemantics::* member, double* result) const {
        return capability(&Semantics::range, [&](Snapshot const&, RangeSemantics const& value) {
            *result = value.*member;
            return S_OK;
        });
    }
    HRESULT selection_flag(bool SelectionSemantics::* member, BOOL* result) const {
        return capability(&Semantics::selection, [&](Snapshot const&, SelectionSemantics const& value) {
            *result = value.*member;
            return S_OK;
        });
    }
    static bool scrollable(ScrollAxis const& axis) { return axis.extent > axis.viewport && axis.viewport > 0.F; }
    HRESULT scroll_percent(bool horizontal, double* result) const {
        return capability(&Semantics::scroll, [&](Snapshot const&, ScrollSemantics const& scroll) {
            auto const& axis = horizontal ? scroll.horizontal : scroll.vertical;
            *result = scrollable(axis) ? std::clamp(100. * axis.offset / (axis.extent - axis.viewport), 0., 100.) : -1.;
            return S_OK;
        });
    }
    HRESULT view_percent(bool horizontal, double* result) const {
        return capability(&Semantics::scroll, [&](Snapshot const&, ScrollSemantics const& scroll) {
            auto const& axis = horizontal ? scroll.horizontal : scroll.vertical;
            *result = scrollable(axis) ? 100. * axis.viewport / axis.extent : 100.;
            return S_OK;
        });
    }
    HRESULT can_scroll(bool horizontal, BOOL* result) const {
        return capability(&Semantics::scroll, [&](Snapshot const&, ScrollSemantics const& scroll) {
            *result = scrollable(horizontal ? scroll.horizontal : scroll.vertical);
            return S_OK;
        });
    }
    HRESULT grid_value(int GridSemantics::* member, int* result) const {
        return capability(&Semantics::grid, [&](Snapshot const&, GridSemantics const& value) {
            *result = value.*member;
            return S_OK;
        });
    }
    HRESULT cell_value(int CellSemantics::* member, int* result) const {
        return capability(&Semantics::cell, [&](Snapshot const&, CellSemantics const& value) {
            *result = value.*member;
            return S_OK;
        });
    }
    HRESULT headers(std::vector<std::string> GridSemantics::* member, SAFEARRAY** result) const {
        *result = nullptr;
        return capability(&Semantics::grid,
                          [&](Snapshot const& tree, GridSemantics const& grid) { return elements(tree, grid.*member, result); });
    }
    HRESULT cell_headers(bool rows, SAFEARRAY** result) const {
        *result = nullptr;
        return capability(&Semantics::cell, [&](Snapshot const& tree, CellSemantics const& cell) -> HRESULT {
            auto const* table = tree.find(cell.grid);
            if (!table || !table->capabilities.grid) {
                return UIA_E_ELEMENTNOTAVAILABLE;
            }
            auto const& grid = *table->capabilities.grid;
            auto const& ids = rows ? grid.row_headers : grid.column_headers;
            auto const  index = static_cast<std::size_t>(rows ? cell.row : cell.column);
            return elements(tree, index < ids.size() ? std::span(&ids[index], 1) : std::span<std::string const>{}, result);
        });
    }

    TextRangeSource text_source() const {
        return {.host = state_,
                .id = id_,
                .text = [state = state_, id = id_, binding = binding_]() -> std::optional<AutomationText> {
                    auto const  snapshot = state->snapshot();
                    auto const* node = snapshot->bound_node(id, binding);
                    if (!state->window.load() || !node || !node->capabilities.text) {
                        return std::nullopt;
                    }
                    return AutomationText{.text = node->value,
                                          .edit = *node->capabilities.text,
                                          .visible = node->bounds,
                                          .origin = {static_cast<float>(snapshot->origin.x), static_cast<float>(snapshot->origin.y)},
                                          .dpi = snapshot->dpi_scale,
                                          .focused = node->focused};
                },
                .element =
                    [state = state_, id = id_, binding = binding_](IRawElementProviderSimple** result) {
                        auto const snapshot = state->snapshot();
                        if (!state->window.load() || !snapshot->bound_node(id, binding)) {
                            *result = nullptr;
                            return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
                        }
                        return create(state, *snapshot, id, result);
                    },
                .select =
                    [state = state_, id = id_, binding = binding_](std::size_t first, std::size_t last, bool reveal) {
                        return state->post(id, binding, reveal ? Action::RevealText : Action::SelectText,
                                           std::format(L"{} {}", first, last));
                    }};
    }

    HRESULT text_ranges(std::size_t first, std::size_t last, SAFEARRAY** result) const {
        ComPtr<ITextRangeProvider> range;
        if (auto const status = make_text_range(text_source(), first, last, range.GetAddressOf()); FAILED(status)) {
            return status;
        }
        IUnknown* entry = range.Get();
        return automation_array(std::span(&entry, 1), result);
    }

    template <class Read> HRESULT native_window(Read read) const {
        auto const window = state_->window.load();
        return window && id_.empty() ? read(window) : UIA_E_ELEMENTNOTAVAILABLE;
    }

    HRESULT native_action(std::function<void(HWND)> callback) const {
        return id_.empty() ? state_->post_window(std::move(callback)) : UIA_E_NOTSUPPORTED;
    }

    HRESULT style_flag(int index, LONG_PTR mask, BOOL* result) const {
        return native_window([&](HWND window) {
            *result = (GetWindowLongPtrW(window, index) & mask) != 0;
            return S_OK;
        });
    }

    static bool native_coordinate(double value) {
        return value >= std::numeric_limits<int>::min() && value <= std::numeric_limits<int>::max();
    }

    HRESULT post(Action action, std::wstring_view value = {}) const { return state_->post(id_, binding_, action, value); }

    Provider(std::shared_ptr<UiAutomation::State> const& state, std::string_view const id, Binding binding)
        : state_(state), id_(id), binding_(std::move(binding)) {}

    SemanticNode const* element(Snapshot const& tree) const {
        if (state_->window.load() == nullptr || tree.nodes.empty()) {
            return nullptr;
        }
        return id_.empty() ? &tree.nodes.front() : tree.bound_node(id_, binding_);
    }

    HRESULT fragment(Snapshot const& tree, SemanticNode const& node, IRawElementProviderFragment** result) const {
        std::string_view const id = node.id;
        return create(state_, tree, id == tree.nodes.front().id ? std::string_view{} : id, result);
    }

    std::shared_ptr<UiAutomation::State> state_;
    std::string                          id_;
    Binding                              binding_;
    std::atomic<ULONG>                   references_{1U};
};
}

UiAutomation::UiAutomation(HWND window) : state_(std::make_shared<State>(window)) {}
UiAutomation::~UiAutomation() { detach(); }

bool UiAutomation::requested() const { return state_->requested; }

LRESULT UiAutomation::object(WPARAM const wparam, LPARAM const lparam, ui::Tree const& tree) {
    if (static_cast<LONG>(lparam) != UiaRootObjectId) {
        return 0;
    }
    state_->requested = true;
    publish(tree);
    ComPtr<Provider> provider;
    if (FAILED(Provider::create(state_, *state_->snapshot(), {}, provider.GetAddressOf()))) {
        return 0;
    }
    return UiaReturnRawElementProvider(state_->window.load(), wparam, lparam, provider.Get());
}

void UiAutomation::publish(ui::Tree const& tree) {
    auto       next = std::make_shared<Snapshot>(tree);
    auto const hwnd = state_->window.load();
    if (hwnd == nullptr || ClientToScreen(hwnd, &next->origin) == FALSE) {
        return;
    }
    auto const dpi = GetDpiForWindow(hwnd);
    if (dpi == 0U) {
        return;
    }
    next->dpi_scale = static_cast<double>(dpi) / static_cast<double>(USER_DEFAULT_SCREEN_DPI);
    auto const focused = [](Snapshot const& snapshot) -> std::string_view {
        auto const match = std::ranges::find(snapshot.nodes, true, &SemanticNode::focused);
        return match != snapshot.nodes.end() ? std::string_view(match->id) : std::string_view{};
    };
    auto const previous = state_->snapshot();
    {
        auto const lock = std::scoped_lock(state_->mutex);
        state_->tree = next;
    }
    if (UiaClientsAreListening() == FALSE) {
        return;
    }
    auto provider_for = [&](std::string_view id) {
        ComPtr<Provider> provider;
        Provider::create(state_, *next, id, provider.GetAddressOf());
        return provider;
    };
    if (auto const focus = focused(*next); !focus.empty() && focus != focused(*previous)) {
        if (auto provider = provider_for(focus)) {
            UiaRaiseAutomationEvent(provider.Get(), UIA_AutomationFocusChangedEventId);
        }
    }
    bool const structure = !std::ranges::equal(next->nodes, previous->nodes, [](SemanticNode const& current, SemanticNode const& old) {
        return current.id == old.id && current.target_id == old.target_id && current.parent_id == old.parent_id && current.role == old.role;
    });
    auto const screen_bounds = [](Snapshot const& snap, Rect bounds) {
        double const s = snap.dpi_scale;
        return std::array<double, 4>{static_cast<double>(snap.origin.x) + static_cast<double>(bounds.x) * s,
                                     static_cast<double>(snap.origin.y) + static_cast<double>(bounds.y) * s,
                                     static_cast<double>(bounds.width) * s, static_cast<double>(bounds.height) * s};
    };
    for (auto const& node : next->nodes) {
        auto const* old = previous->find(node.id);
        if (!old || old->target_id != node.target_id) {
            continue;
        }
        auto const old_screen = screen_bounds(*previous, old->bounds);
        auto const new_screen = screen_bounds(*next, node.bounds);
        bool const bounds_changed = old_screen != new_screen;
        if (!bounds_changed && old->enabled == node.enabled && old->value == node.value && old->label == node.label &&
            old->capabilities == node.capabilities) {
            continue;
        }
        auto provider = provider_for(node.id == next->nodes.front().id ? std::string_view{} : node.id);
        if (!provider) {
            continue;
        }
        auto notify = [&](PROPERTYID id, VARIANT before, VARIANT after) {
            UiaRaiseAutomationPropertyChangedEvent(provider.Get(), id, before, after);
            VariantClear(&before);
            VariantClear(&after);
        };
        auto rect_variant = [](std::array<double, 4> const& r) {
            VARIANT result{};
            auto*   array = SafeArrayCreateVector(VT_R8, 0, 4);
            if (array) {
                for (LONG idx = 0; idx < 4; ++idx) {
                    double v = r[static_cast<std::size_t>(idx)];
                    static_cast<void>(SafeArrayPutElement(array, &idx, &v));
                }
                result.vt = VT_ARRAY | VT_R8;
                result.parray = array;
            }
            return result;
        };
        if (bounds_changed) {
            notify(UIA_BoundingRectanglePropertyId, rect_variant(old_screen), rect_variant(new_screen));
        }
        auto integer = [](int value) {
            VARIANT result{};
            result.vt = VT_I4;
            result.lVal = value;
            return result;
        };
        auto number = [](double value) {
            VARIANT result{};
            result.vt = VT_R8;
            result.dblVal = value;
            return result;
        };
        auto boolean = [](bool value) {
            VARIANT result{};
            result.vt = VT_BOOL;
            result.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
            return result;
        };
        auto string = [](std::wstring const& value) {
            VARIANT result{};
            result.vt = VT_BSTR;
            result.bstrVal = bstr(value);
            return result;
        };
        auto const& before = old->capabilities;
        auto const& after = node.capabilities;
        if (old->enabled != node.enabled) {
            notify(UIA_IsEnabledPropertyId, boolean(old->enabled), boolean(node.enabled));
        }
        if (old->label != node.label) {
            notify(UIA_NamePropertyId, string(old->label), string(node.label));
        }
        if (old->value != node.value && (after.text || supports(node, Action::SetValue))) {
            notify(UIA_ValueValuePropertyId, string(old->value), string(node.value));
            if (after.text) {
                UiaRaiseAutomationEvent(provider.Get(), UIA_Text_TextChangedEventId);
            }
        }
        if (before.toggle && after.toggle && before.toggle != after.toggle) {
            notify(UIA_ToggleToggleStatePropertyId, integer(static_cast<int>(*before.toggle)), integer(static_cast<int>(*after.toggle)));
        }
        if (before.expansion && after.expansion && before.expansion != after.expansion) {
            auto state = [](ExpansionState value) {
                return value == ExpansionState::Leaf       ? ExpandCollapseState_LeafNode
                       : value == ExpansionState::Expanded ? ExpandCollapseState_Expanded
                                                           : ExpandCollapseState_Collapsed;
            };
            notify(UIA_ExpandCollapseExpandCollapseStatePropertyId, integer(state(*before.expansion)), integer(state(*after.expansion)));
        }
        if (before.range && after.range && before.range->value != after.range->value) {
            notify(UIA_RangeValueValuePropertyId, number(before.range->value), number(after.range->value));
        }
        if (before.selection && after.selection && before.selection != after.selection) {
            UiaRaiseAutomationEvent(provider.Get(), UIA_Selection_InvalidatedEventId);
        }
        if (before.item && after.item && before.item->selected != after.item->selected) {
            notify(UIA_SelectionItemIsSelectedPropertyId, boolean(before.item->selected), boolean(after.item->selected));
        }
        if (before.scroll && after.scroll && before.scroll != after.scroll) {
            auto percent = [](ScrollAxis const& axis) {
                return axis.extent > axis.viewport ? 100. * axis.offset / (axis.extent - axis.viewport) : -1.;
            };
            if (before.scroll->horizontal != after.scroll->horizontal) {
                notify(UIA_ScrollHorizontalScrollPercentPropertyId, number(percent(before.scroll->horizontal)),
                       number(percent(after.scroll->horizontal)));
            }
            if (before.scroll->vertical != after.scroll->vertical) {
                notify(UIA_ScrollVerticalScrollPercentPropertyId, number(percent(before.scroll->vertical)),
                       number(percent(after.scroll->vertical)));
            }
        }
        if (before.text && after.text && (before.text->anchor != after.text->anchor || before.text->caret != after.text->caret)) {
            UiaRaiseAutomationEvent(provider.Get(), UIA_Text_TextSelectionChangedEventId);
        }
    }
    if (structure) {
        if (auto provider = provider_for({})) {
            UiaRaiseStructureChangedEvent(provider.Get(), StructureChangeType_ChildrenInvalidated, nullptr, 0);
        }
    }
}

void UiAutomation::perform_pending(ui::Tree& tree) {
    std::vector<State::Pending> pending;
    {
        auto const lock = std::scoped_lock(state_->mutex);
        pending.swap(state_->pending);
    }
    for (auto const& [id, binding, action, value, window_action] : pending) {
        if (window_action) {
            if (auto const hwnd = state_->window.load()) {
                window_action(hwnd);
            }
            continue;
        }
        Snapshot const current(tree);
        auto const*    target = current.bound_node(id, binding);
        if (!state_->window.load() || !target || !target->enabled || !supports(*target, action) || !tree.perform(id, action, value)) {
            core::log(core::LogLevel::Debug, "accessibility", "A queued action no longer applies to its target.");
        }
    }
}

void UiAutomation::detach() {
    auto       lock = std::unique_lock(state_->mutex);
    auto const window = state_->window.exchange(nullptr);
    state_->pending.clear();
    lock.unlock();
    if (window != nullptr && requested()) {
        static_cast<void>(UiaReturnRawElementProvider(window, 0U, 0, nullptr));
    }
}
} // namespace tajs::ui
