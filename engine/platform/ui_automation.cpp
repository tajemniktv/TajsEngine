#include "engine/platform/ui_automation.h"

#include <oleauto.h>
#include <UIAutomation.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <limits>
#include <mutex>
#include <utility>

namespace tajs::platform
    {
    namespace
        {
        using ui::Action;
        using ui::Role;
        using ui::SemanticNode;

        struct Snapshot
            {
            std::vector <SemanticNode> nodes;
            POINT                      origin{};
            double                     dpi_scale = 1;

            const SemanticNode * find(std::string_view key) const
                {
                const auto element = std::ranges::find(nodes, key, &SemanticNode::id);
                return element == nodes . end() ? nullptr : &*element;
                }
            };

        bool supports(const SemanticNode & node, Action action)
            {
            return std::ranges::find(node . actions, action) != node . actions . end();
            }

        CONTROLTYPEID control_type(Role role)
            {
            switch (role)
                {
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
                default:
                    return UIA_GroupControlTypeId;
                }
            }

        BSTR bstr(std::wstring_view value)
            {
            if (value . size() > std::numeric_limits <UINT>::max())
                return nullptr;
            return SysAllocStringLen(value . data(), static_cast <UINT>(value . size()));
            }

        HRESULT automation_id(std::string_view utf8, BSTR & result)
            {
            result = nullptr;
            if (utf8 . empty())
                {
                result = bstr({});
                return result ? S_OK : E_OUTOFMEMORY;
                }
            if (utf8 . size() > std::numeric_limits <int>::max())
                return E_INVALIDARG;
            const auto bytes = static_cast <int>(utf8 . size());
            const int length = MultiByteToWideChar(CP_UTF8, 0, utf8 . data(), bytes, nullptr, 0);
            if (length == 0)
                return HRESULT_FROM_WIN32(GetLastError());
            auto * value = SysAllocStringLen(nullptr, static_cast <UINT>(length));
            if (!value)
                return E_OUTOFMEMORY;
            if (MultiByteToWideChar(CP_UTF8, 0, utf8 . data(), bytes, value, length) == 0)
                {
                const HRESULT error = HRESULT_FROM_WIN32(GetLastError());
                SysFreeString(value);
                return error;
                }
            result = value;
            return S_OK;
            }
        }

    struct UiAutomation::State
        {
        struct Pending
            {
            std::string  id;
            ui::Action   action;
            std::wstring value;
            };

        explicit                         State(HWND handle) : window(handle) {}
        std::mutex                       mutex;
        std::atomic <HWND>               window;
        bool                             requested = false;
        std::shared_ptr <const Snapshot> tree      = std::make_shared <Snapshot>();
        std::vector <Pending>            pending;

        std::shared_ptr <const Snapshot> snapshot()
            {
            const auto lock = std::scoped_lock(mutex);
            return tree;
            }

        HRESULT post(const std::string & id, Action action, std::wstring_view value = {})
            {
            const auto   lock = std::scoped_lock(mutex);
            const auto * node = tree -> find(id);
            const auto   hwnd = window . load();
            if (!hwnd || !node)
                return UIA_E_ELEMENTNOTAVAILABLE;
            if (!node -> enabled)
                return UIA_E_ELEMENTNOTENABLED;
            if (!supports(*node, action))
                return UIA_E_NOTSUPPORTED;
            pending . push_back({id, action, std::wstring(value)});
            if (!PostMessageW(hwnd, UiAutomation::action_message, 0, 0))
                {
                pending . pop_back();
                return UIA_E_ELEMENTNOTAVAILABLE;
                }
            return S_OK;
            }
        };

    namespace
        {
        class Provider final : public IRawElementProviderSimple,
                               public IRawElementProviderFragment,
                               public IRawElementProviderFragmentRoot,
                               public IInvokeProvider,
                               public IValueProvider
            {
            public:
                Provider(std::shared_ptr <UiAutomation::State> state, std::string id = {})
                    : state_(std::move(state)),
                      id_(std::move(id)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void ** result) override
                    {
                    if (!result)
                        return E_POINTER;
                    *result = nullptr;
                    if (iid == __uuidof(IUnknown) || iid == __uuidof(IRawElementProviderSimple))
                        *result = static_cast <IRawElementProviderSimple *>(this);
                    else if (iid == __uuidof(IRawElementProviderFragment))
                        *result = static_cast <IRawElementProviderFragment *>(this);
                    else if (iid == __uuidof(IRawElementProviderFragmentRoot) && id_ . empty())
                        *result = static_cast <IRawElementProviderFragmentRoot *>(this);
                    else if (iid == __uuidof(IInvokeProvider))
                        *result = static_cast <IInvokeProvider *>(this);
                    else if (iid == __uuidof(IValueProvider))
                        *result = static_cast <IValueProvider *>(this);
                    else
                        return E_NOINTERFACE;
                    AddRef();
                    return S_OK;
                    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

    ULONG STDMETHODCALLTYPE Release() override
                    {
                    const auto remaining = --references_;
                    if (!remaining)
                        delete this;
                    return remaining;
                    }

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions * result) override
                    {
                    *result = ProviderOptions_ServerSideProvider;
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple ** result) override
                    {
                    *result = nullptr;
                    if (!id_ . empty())
                        return S_OK;
                    const auto hwnd = state_ -> window . load();
                    return hwnd ? UiaHostProviderFromHwnd(hwnd, result) : UIA_E_ELEMENTNOTAVAILABLE;
                    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID pattern, IUnknown ** result) override
                    {
                    *result           = nullptr;
                    const auto   tree = state_ -> snapshot();
                    const auto * node = element(*tree);
                    if (!node)
                        return UIA_E_ELEMENTNOTAVAILABLE;
                    if (pattern == UIA_InvokePatternId && supports(*node, Action::Activate))
                        return QueryInterface(__uuidof(IInvokeProvider), reinterpret_cast <void **>(result));
                    if (pattern == UIA_ValuePatternId && supports(*node, Action::SetValue))
                        return QueryInterface(__uuidof(IValueProvider), reinterpret_cast <void **>(result));
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property, VARIANT * result) override
                    {
                    VariantInit(result);
                    const auto   tree = state_ -> snapshot();
                    const auto * node = element(*tree);
                    if (!node)
                        return UIA_E_ELEMENTNOTAVAILABLE;
                    const auto boolean = [&](bool value)
                        {
                        result -> vt      = VT_BOOL;
                        result -> boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
                        };
                    switch (property)
                        {
                        case UIA_NamePropertyId:
                            {
                            auto * name = bstr(node -> id . starts_with("title.") && !node -> value . empty() ? node -> value : node -> label);
                            if (!name)
                                return E_OUTOFMEMORY;
                            result -> vt      = VT_BSTR;
                            result -> bstrVal = name;
                            return S_OK;
                            }
                        case UIA_AutomationIdPropertyId:
                            {
                            BSTR id = nullptr;
                            const auto status = automation_id(node -> id, id);
                            if (FAILED(status))
                                return status;
                            result -> vt      = VT_BSTR;
                            result -> bstrVal = id;
                            return S_OK;
                            }
                        case UIA_ControlTypePropertyId:
                            result -> vt = VT_I4;
                            result -> lVal = control_type(node -> role);
                            break;
                        case UIA_IsEnabledPropertyId:
                            boolean(node -> enabled);
                            break;
                        case UIA_HasKeyboardFocusPropertyId:
                            boolean(node -> focused);
                            break;
                        case UIA_IsKeyboardFocusablePropertyId:
                            boolean(supports(*node, Action::Focus));
                            break;
                        case UIA_IsOffscreenPropertyId:
                            boolean(node -> bounds . empty());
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

    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment ** result) override
                    {
                    *result           = nullptr;
                    const auto   tree = state_ -> snapshot();
                    const auto * node = element(*tree);
                    if (!node)
                        return UIA_E_ELEMENTNOTAVAILABLE;
                    const SemanticNode * target = nullptr;
                    if (direction == NavigateDirection_Parent && !id_ . empty())
                        {
                        target = tree -> find(node -> parent_id);
                        }
                    else if (direction == NavigateDirection_FirstChild || direction == NavigateDirection_LastChild)
                        {
                        for (const auto & child : tree -> nodes)
                            {
                            if (child . parent_id != node -> id)
                                continue;
                            target = &child;
                            if (direction == NavigateDirection_FirstChild)
                                break;
                            }
                        }
                    else if (!id_ . empty())
                        {
                        const SemanticNode * previous = nullptr;
                        bool                 seen     = false;
                        for (const auto & sibling : tree -> nodes)
                            {
                            if (sibling . parent_id != node -> parent_id)
                                continue;
                            if (sibling . id == node -> id)
                                {
                                if (direction == NavigateDirection_PreviousSibling)
                                    {
                                    target = previous;
                                    break;
                                    }
                                seen = true;
                                }
                            else if (seen && direction == NavigateDirection_NextSibling)
                                {
                                target = &sibling;
                                break;
                                }
                            previous = &sibling;
                            }
                        }
                    if (target)
                        *result = provider(*tree, *target);
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY ** result) override
                    {
                    *result = nullptr;
                    if (id_ . empty())
                        return S_OK;
                    std::uint64_t id = 14695981039346656037ull;
                    for (unsigned char ch : id_)
                        id = (id ^ ch) * 1099511628211ull;
                    const LONG values[]{
                            UiaAppendRuntimeId,
                            std::bit_cast <LONG>(static_cast <std::uint32_t>(id >> 32)),
                            std::bit_cast <LONG>(static_cast <std::uint32_t>(id))
                            };
                    auto *    array = SafeArrayCreateVector(VT_I4, 0, 3);
                    if (!array)
                        return E_OUTOFMEMORY;
                    for (LONG i = 0; i < 3; ++i)
                        {
                        auto value = values[i];
                        if (const auto status = SafeArrayPutElement(array, &i, &value); FAILED(status))
                            {
                            SafeArrayDestroy(array);
                            return status;
                            }
                        }
                    *result = array;
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect * result) override
                    {
                    const auto   tree = state_ -> snapshot();
                    const auto * node = element(*tree);
                    if (!node)
                        return UIA_E_ELEMENTNOTAVAILABLE;
                    const auto b = node -> bounds;
                    const auto s = tree -> dpi_scale;
                    *result      = {tree -> origin . x + b . x * s, tree -> origin . y + b . y * s, b . width * s, b . height * s};
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY ** result) override
                    {
                    *result = nullptr;
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE SetFocus() override { return state_ -> post(id_, Action::Focus); }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot ** result) override
                    {
                    *result = new Provider(state_);
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y, IRawElementProviderFragment ** result) override
                    {
                    *result              = nullptr;
                    const auto      tree = state_ -> snapshot();
                    const ui::Point location{
                            static_cast <float>((x - tree -> origin . x) / tree -> dpi_scale),
                            static_cast <float>((y - tree -> origin . y) / tree -> dpi_scale)
                            };
                    for (auto it = tree -> nodes . rbegin(); it != tree -> nodes . rend(); ++it)
                        {
                        if (it -> bounds . contains(location))
                            {
                            *result = provider(*tree, *it);
                            break;
                            }
                        }
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment ** result) override
                    {
                    *result          = nullptr;
                    const auto tree  = state_ -> snapshot();
                    const auto focus = std::ranges::find(tree -> nodes, true, &SemanticNode::focused);
                    if (focus != tree -> nodes . end())
                        *result = provider(*tree, *focus);
                    return S_OK;
                    }

    HRESULT STDMETHODCALLTYPE Invoke() override { return state_ -> post(id_, Action::Activate); }

    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR value) override
                    {
                    return value ? state_ -> post(id_, Action::SetValue, value) : E_INVALIDARG;
                    }

    HRESULT STDMETHODCALLTYPE get_Value(BSTR * result) override
                    {
                    const auto   tree = state_ -> snapshot();
                    const auto * node = element(*tree);
                    *result           = node ? bstr(node -> value) : nullptr;
                    return !node ? UIA_E_ELEMENTNOTAVAILABLE : *result ? S_OK : E_OUTOFMEMORY;
                    }

    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL * result) override
                    {
                    const auto   tree = state_ -> snapshot();
                    const auto * node = element(*tree);
                    if (!node)
                        return UIA_E_ELEMENTNOTAVAILABLE;
                    *result = !supports(*node, Action::SetValue);
                    return S_OK;
                    }

            private:
                const SemanticNode * element(const Snapshot & tree) const
                    {
                    if (!state_ -> window || tree . nodes . empty())
                        return nullptr;
                    return id_ . empty() ? &tree . nodes . front() : tree . find(id_);
                    }

                IRawElementProviderFragment * provider(const Snapshot & tree, const SemanticNode & node) const
                    {
                    return new Provider(state_, node . id == tree . nodes . front() . id ? std::string{} : node . id);
                    }

                std::shared_ptr <UiAutomation::State> state_;
                std::string                           id_;
                std::atomic <ULONG>                   references_{1};
            };
        }

    UiAutomation::UiAutomation(HWND window) : state_(std::make_shared <State>(window)) {}
    UiAutomation::~UiAutomation() { detach(); }

    bool UiAutomation::requested() const { return state_ -> requested; }

    LRESULT UiAutomation::object(WPARAM wparam, LPARAM lparam, ui::Tree & tree)
        {
        if (static_cast <LONG>(lparam) != UiaRootObjectId)
            return 0;
        state_ -> requested = true;
        publish(tree);
        auto *     provider = new Provider(state_);
        const auto result   = UiaReturnRawElementProvider(state_ -> window . load(), wparam, lparam, provider);
        provider -> Release();
        return result;
        }

    void UiAutomation::publish(const ui::Tree & tree)
        {
        auto next       = std::make_shared <Snapshot>();
        next -> nodes   = tree . semantics();
        const auto hwnd = state_ -> window . load();
        if (!hwnd || !ClientToScreen(hwnd, &next -> origin))
            return;
        const auto dpi = GetDpiForWindow(hwnd);
        if (dpi == 0)
            return;
        next -> dpi_scale = dpi / static_cast <double>(USER_DEFAULT_SCREEN_DPI);
        const auto focused = [](const Snapshot & snapshot) -> std::string
            {
            const auto match = std::ranges::find(snapshot . nodes, true, &SemanticNode::focused);
            return match != snapshot . nodes . end() ? match -> id : std::string{};
            };
        const auto focus   = focused(*next);
        const bool changed = focus != focused(*state_ -> snapshot());
        {
            const auto lock = std::scoped_lock(state_ -> mutex);
            state_ -> tree  = std::move(next);
        }
        if (changed && !focus . empty() && UiaClientsAreListening())
            {
            auto * provider = new Provider(state_, focus);
            UiaRaiseAutomationEvent(provider, UIA_AutomationFocusChangedEventId);
            provider -> Release();
            }
        }

    void UiAutomation::perform_pending(ui::Tree & tree)
        {
        std::vector <State::Pending> pending;
        {
            const auto lock = std::scoped_lock(state_ -> mutex);
            pending . swap(state_ -> pending);
        }
        for (const auto & command : pending)
            tree . perform(command . id, command . action, command . value);
        }

    void UiAutomation::detach()
        {
        HWND window = nullptr;
        {
            const auto lock = std::scoped_lock(state_ -> mutex);
            window          = state_ -> window . exchange(nullptr);
            state_ -> pending . clear();
        }
        if (window && requested())
            UiaReturnRawElementProvider(window, 0, 0, nullptr);
        }
    } // namespace tajs::platform
