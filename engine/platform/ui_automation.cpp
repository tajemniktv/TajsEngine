#include "engine/platform/ui_automation.h"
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
#include <memory>
#include <mutex>
#include <new>
#include <utility>

namespace tajs::platform
    {
    namespace
        {
        using ui::Action;
        using ui::Role;
        using ui::SemanticNode;
        using Microsoft::WRL::ComPtr;

        struct Snapshot
            {
            std::vector <SemanticNode> nodes;
            POINT                      origin{};
            double                     dpi_scale = 1.0;

            [[nodiscard]] SemanticNode const * find(std::string_view const key) const
                {
                auto const element = std::ranges::find(nodes, key, &SemanticNode::id);
                return element == nodes . end() ? nullptr : &*element;
                }
            };

        bool supports(SemanticNode const & node, Action const action)
            {
            return std::ranges::find(node . actions, action) != node . actions . end();
            }

        CONTROLTYPEID control_type(Role const role)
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

        BSTR bstr(std::wstring_view const value)
            {
            if (value . size() > std::numeric_limits <UINT>::max())
                {
                return nullptr;
                }
            return SysAllocStringLen(value . data(), static_cast <UINT>(value . size()));
            }

        HRESULT automation_id(std::string_view const utf8, BSTR & result)
            {
            result = nullptr;
            if (utf8 . empty())
                {
                result = bstr({});
                return result != nullptr ? S_OK : E_OUTOFMEMORY;
                }
            if (utf8 . size() > static_cast <std::size_t>(std::numeric_limits <int>::max()))
                {
                return E_INVALIDARG;
                }
            auto const bytes = static_cast <int>(utf8 . size());
            constexpr UINT code_page{CP_UTF8};
            int const length = MultiByteToWideChar(code_page, 0U, utf8 . data(), bytes, nullptr, 0);
            if (length == 0)
                {
                return HRESULT_FROM_WIN32(GetLastError());
                }
            auto * value = SysAllocStringLen(nullptr, static_cast <UINT>(length));
            if (value == nullptr)
                {
                return E_OUTOFMEMORY;
                }
            if (MultiByteToWideChar(code_page, 0U, utf8 . data(), bytes, value, length) == 0)
                {
                HRESULT const error = HRESULT_FROM_WIN32(GetLastError());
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
            Action       action;
            std::wstring value;
            };

        explicit                         State(HWND handle) : window(handle) {}
        std::mutex                       mutex;
        std::atomic <HWND>               window;
        bool                             requested = false;
        std::shared_ptr <Snapshot const> tree      = std::make_shared <Snapshot>();
        std::vector <Pending>            pending;

        std::shared_ptr <Snapshot const> snapshot()
            {
            auto const lock = std::scoped_lock(mutex);
            return tree;
            }

        HRESULT post(std::string const & id, Action const action, std::wstring_view const value = {}) noexcept try
            {
            auto const   lock = std::scoped_lock(mutex);
            auto const * node = tree -> find(id);
            auto const   hwnd = window . load();
            if (hwnd == nullptr || node == nullptr)
                {
                return UIA_E_ELEMENTNOTAVAILABLE;
                }
            if (!node -> enabled)
                {
                return static_cast <HRESULT>(UIA_E_ELEMENTNOTENABLED);
                }
            if (!supports(*node, action))
                {
                return UIA_E_NOTSUPPORTED;
                }
            pending . push_back({.id = id, .action = action, .value = std::wstring(value)});
            if (PostMessageW(hwnd, action_message, 0U, 0) == FALSE)
                {
                pending . pop_back();
                return UIA_E_ELEMENTNOTAVAILABLE;
                }
            return S_OK;
            }
        catch (std::bad_alloc const &)
            {
            return E_OUTOFMEMORY;
            }
        catch (...)
            {
            return E_FAIL;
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
                template <typename Interface>
                static HRESULT create(std::shared_ptr <UiAutomation::State> const & state, std::string_view const id,
                                      Interface ** result) noexcept
                    {
                    *result = nullptr;
                    try
                        {
                        *result = new Provider(state, id);
                        return S_OK;
                        }
                    catch (std::bad_alloc const &)
                        {
                        return E_OUTOFMEMORY;
                        }
                    catch (...)
                        {
                        return E_FAIL;
                        }
                    }

                HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void ** result) override
                    {
                    if (result == nullptr)
                        {
                        return E_POINTER;
                        }
                    *result = nullptr;
                    if (iid == __uuidof(IUnknown) || iid == __uuidof(IRawElementProviderSimple))
                        {
                        *result = static_cast <IRawElementProviderSimple *>(this);
                        }
                    else if (iid == __uuidof(IRawElementProviderFragment))
                        {
                        *result = static_cast <IRawElementProviderFragment *>(this);
                        }
                    else if (iid == __uuidof(IRawElementProviderFragmentRoot) && id_ . empty())
                        {
                        *result = static_cast <IRawElementProviderFragmentRoot *>(this);
                        }
                    else if (iid == __uuidof(IInvokeProvider))
                        {
                        *result = static_cast <IInvokeProvider *>(this);
                        }
                    else if (iid == __uuidof(IValueProvider))
                        {
                        *result = static_cast <IValueProvider *>(this);
                        }
                    else
                        {
                        return E_NOINTERFACE;
                        }
                    static_cast <void>(AddRef());
                    return S_OK;
                    }

                ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

                ULONG STDMETHODCALLTYPE Release() override
                    {
                    auto const remaining = --references_;
                    if (remaining == 0U)
                        {
                        delete this;
                        }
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
                        {
                        return S_OK;
                        }
                    auto const hwnd = state_ -> window . load();
                    return hwnd != nullptr ? UiaHostProviderFromHwnd(hwnd, result) : UIA_E_ELEMENTNOTAVAILABLE;
                    }

                HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID const pattern, IUnknown ** result) override
                    {
                    *result           = nullptr;
                    auto const   tree = state_ -> snapshot();
                    auto const * node = element(*tree);
                    if (node == nullptr)
                        {
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    if (pattern == UIA_InvokePatternId && supports(*node, Action::Activate))
                        {
                        *result = static_cast <IInvokeProvider *>(this);
                        }
                    if (pattern == UIA_ValuePatternId && supports(*node, Action::SetValue))
                        {
                        *result = static_cast <IValueProvider *>(this);
                        }
                    if (*result != nullptr)
                        {
                        static_cast <void>(AddRef());
                        }
                    return S_OK;
                    }

                HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID const property, VARIANT * result) override
                    {
                    VariantInit(result);
                    auto const   tree = state_ -> snapshot();
                    auto const * node = element(*tree);
                    if (node == nullptr)
                        {
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    auto const boolean = [&](bool const value)
                        {
                        result -> vt      = static_cast <VARTYPE>(VT_BOOL);
                        result -> boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
                        };
                    switch (property)
                        {
                        case UIA_NamePropertyId:
                            {
                            auto * name = bstr(node -> id . starts_with("title.") && !node -> value . empty() ? node -> value : node -> label);
                            if (name == nullptr)
                                {
                                return E_OUTOFMEMORY;
                                }
                            result -> vt      = static_cast <VARTYPE>(VT_BSTR);
                            result -> bstrVal = name;
                            return S_OK;
                            }
                        case UIA_AutomationIdPropertyId:
                            {
                            BSTR id = nullptr;
                            if (auto const status = automation_id(node -> id, id); FAILED(status))
                                {
                                return status;
                                }
                            result -> vt      = static_cast <VARTYPE>(VT_BSTR);
                            result -> bstrVal = id;
                            return S_OK;
                            }
                        case UIA_ControlTypePropertyId:
                            result -> vt = static_cast <VARTYPE>(VT_I4);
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

                HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection const direction, IRawElementProviderFragment ** result) override
                    {
                    *result           = nullptr;
                    auto const   tree = state_ -> snapshot();
                    auto const * node = element(*tree);
                    if (node == nullptr)
                        {
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    SemanticNode const * target = nullptr;
                    if (direction == NavigateDirection_Parent && !id_ . empty())
                        {
                        target = tree -> find(node -> parent_id);
                        }
                    else if (direction == NavigateDirection_FirstChild || direction == NavigateDirection_LastChild)
                        {
                        for (auto const & child : tree -> nodes)
                            {
                            if (child . parent_id != node -> id)
                                {
                                continue;
                                }
                            target = &child;
                            if (direction == NavigateDirection_FirstChild)
                                {
                                break;
                                }
                            }
                        }
                    else if (!id_ . empty())
                        {
                        SemanticNode const * previous = nullptr;
                        bool                 seen     = false;
                        for (auto const & sibling : tree -> nodes)
                            {
                            if (sibling . parent_id != node -> parent_id)
                                {
                                continue;
                                }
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
                    if (target != nullptr)
                        {
                        return fragment(*tree, *target, result);
                        }
                    return S_OK;
                    }

                HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY ** result) override
                    {
                    *result = nullptr;
                    if (id_ . empty())
                        {
                        return S_OK;
                        }
                    std::uint64_t id = 14695981039346656037ULL;
                    for (char const ch : id_)
                        {
                        id = (id ^ static_cast <unsigned char>(ch)) * 1099511628211ULL;
                        }
                    constexpr ULONG runtime_id_size = 3UL;
                    std::array <LONG, runtime_id_size> const values{
                            UiaAppendRuntimeId,
                            std::bit_cast <LONG>(static_cast <std::uint32_t>(id >> 32)),
                            std::bit_cast <LONG>(static_cast <std::uint32_t>(id))
                            };
                    constexpr VARTYPE runtime_id_type{VT_I4};
                    std::unique_ptr <SAFEARRAY, decltype(&SafeArrayDestroy)> array(
                        SafeArrayCreateVector(runtime_id_type, 0L, runtime_id_size), SafeArrayDestroy);
                    if (!array)
                        {
                        return E_OUTOFMEMORY;
                        }
                    LONG index = 0L;
                    for (auto value : values)
                        {
                        if (auto const status = SafeArrayPutElement(array . get(), &index, &value); FAILED(status))
                            {
                            return status;
                            }
                        ++index;
                        }
                    *result = array . release();
                    return S_OK;
                    }

                HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect * result) override
                    {
                    auto const   tree = state_ -> snapshot();
                    auto const * node = element(*tree);
                    if (node == nullptr)
                        {
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    auto const [x, y, width, height] = node -> bounds;
                    auto const s = tree -> dpi_scale;
                    *result      = {
                            .left = static_cast <double>(tree -> origin . x) + x * s,
                            .top = static_cast <double>(tree -> origin . y) + y * s,
                            .width = width * s,
                            .height = height * s
                            };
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
                    if (state_ -> window . load() == nullptr)
                        {
                        *result = nullptr;
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    return create(state_, {}, result);
                    }

                HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double const x, double const y, IRawElementProviderFragment ** result) override
                    {
                    *result            = nullptr;
                    if (state_ -> window . load() == nullptr)
                        {
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    auto const tree    = state_ -> snapshot();
                    auto const local_x = (x - static_cast <double>(tree -> origin . x)) / tree -> dpi_scale;
                    auto const local_y = (y - static_cast <double>(tree -> origin . y)) / tree -> dpi_scale;
                    if (constexpr auto coordinate_limit = static_cast <double>(std::numeric_limits <float>::max());
                        !(std::abs(local_x) <= coordinate_limit && std::abs(local_y) <= coordinate_limit))
                        {
                        return S_OK;
                        }
                    ui::Point const location{.x = static_cast <float>(local_x), .y = static_cast <float>(local_y)};
                    for (auto it = tree -> nodes . rbegin(); it != tree -> nodes . rend(); ++it)
                        {
                        if (it -> bounds . contains(location))
                            {
                            return fragment(*tree, *it, result);
                            }
                        }
                    return S_OK;
                    }

                HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment ** result) override
                    {
                    *result          = nullptr;
                    if (state_ -> window . load() == nullptr)
                        {
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    auto const tree  = state_ -> snapshot();
                    if (auto const focus = std::ranges::find(tree -> nodes, true, &SemanticNode::focused); focus != tree -> nodes . end())
                        {
                        return fragment(*tree, *focus, result);
                        }
                    return S_OK;
                    }

                HRESULT STDMETHODCALLTYPE Invoke() override { return state_ -> post(id_, Action::Activate); }

                HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR value) override
                    {
                    return value != nullptr ? state_ -> post(id_, Action::SetValue, value) : E_INVALIDARG;
                    }

                HRESULT STDMETHODCALLTYPE get_Value(BSTR * result) override
                    {
                    auto const   tree = state_ -> snapshot();
                    auto const * node = element(*tree);
                    if (node == nullptr)
                        {
                        *result = nullptr;
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    *result = bstr(node -> value);
                    return *result != nullptr ? S_OK : E_OUTOFMEMORY;
                    }

                HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL * result) override
                    {
                    auto const   tree = state_ -> snapshot();
                    auto const * node = element(*tree);
                    if (node == nullptr)
                        {
                        return UIA_E_ELEMENTNOTAVAILABLE;
                        }
                    *result = supports(*node, Action::SetValue) ? FALSE : TRUE;
                    return S_OK;
                    }

            private:
                Provider(std::shared_ptr <UiAutomation::State> const & state, std::string_view const id)
                    : state_(state), id_(id) {}

                SemanticNode const * element(Snapshot const & tree) const
                    {
                    if (state_ -> window . load() == nullptr || tree . nodes . empty())
                        {
                        return nullptr;
                        }
                    return id_ . empty() ? &tree . nodes . front() : tree . find(id_);
                    }

                HRESULT fragment(Snapshot const & tree, SemanticNode const & node, IRawElementProviderFragment ** result) const
                    {
                    std::string_view const id = node . id;
                    return create(state_, id == tree . nodes . front() . id ? std::string_view{} : id, result);
                    }

                std::shared_ptr <UiAutomation::State> state_;
                std::string                           id_;
                std::atomic <ULONG>                   references_{1U};
            };
        }

    UiAutomation::UiAutomation(HWND window) : state_(std::make_shared <State>(window)) {}
    UiAutomation::~UiAutomation() { detach(); }

    bool UiAutomation::requested() const { return state_ -> requested; }

    LRESULT UiAutomation::object(WPARAM const wparam, LPARAM const lparam, ui::Tree const & tree)
        {
        if (static_cast <LONG>(lparam) != UiaRootObjectId)
            {
            return 0;
            }
        state_ -> requested = true;
        publish(tree);
        ComPtr <Provider> provider;
        if (FAILED(Provider::create(state_, {}, provider . GetAddressOf())))
            {
            return 0;
            }
        return UiaReturnRawElementProvider(state_ -> window . load(), wparam, lparam, provider . Get());
        }

    void UiAutomation::publish(ui::Tree const & tree)
        {
        auto next       = std::make_shared <Snapshot>();
        next -> nodes   = tree . semantics();
        auto const hwnd = state_ -> window . load();
        if (hwnd == nullptr || ClientToScreen(hwnd, &next -> origin) == FALSE)
            {
            return;
            }
        auto const dpi = GetDpiForWindow(hwnd);
        if (dpi == 0U)
            {
            return;
            }
        next -> dpi_scale = static_cast <double>(dpi) / static_cast <double>(USER_DEFAULT_SCREEN_DPI);
        auto const focused = [](Snapshot const & snapshot) -> std::string_view
            {
            auto const match = std::ranges::find(snapshot . nodes, true, &SemanticNode::focused);
            return match != snapshot . nodes . end() ? std::string_view(match -> id) : std::string_view{};
            };
        std::string const focus(focused(*next));
        bool const changed = focus != focused(*state_ -> snapshot());
        {
            auto const lock = std::scoped_lock(state_ -> mutex);
            state_ -> tree  = std::move(next);
        }
        if (changed && !focus . empty() && UiaClientsAreListening() != FALSE)
            {
            ComPtr <Provider> provider;
            auto status = Provider::create(state_, focus, provider . GetAddressOf());
            if (SUCCEEDED(status))
                {
                status = UiaRaiseAutomationEvent(provider . Get(), UIA_AutomationFocusChangedEventId);
                }
            if (FAILED(status))
                {
                log_format(core::LogLevel::Debug, "accessibility", "Focus notification failed (HRESULT 0x{:08X})",
                                 static_cast <std::uint32_t>(status));
                }
            }
        }

    void UiAutomation::perform_pending(ui::Tree & tree)
        {
        std::vector <State::Pending> pending;
        {
            auto const lock = std::scoped_lock(state_ -> mutex);
            pending . swap(state_ -> pending);
        }
        for (auto const & [id, action, value] : pending)
            {
            if (!tree . perform(id, action, value))
                {
                core::log(core::LogLevel::Debug, "accessibility", "A queued action no longer applies to its target.");
                }
            }
        }

    void UiAutomation::detach()
        {
        auto       lock   = std::unique_lock(state_ -> mutex);
        auto const window = state_ -> window . exchange(nullptr);
        state_ -> pending . clear();
        lock . unlock();
        if (window != nullptr && requested())
            {
            static_cast <void>(UiaReturnRawElementProvider(window, 0U, 0, nullptr));
            }
        }
    } // namespace tajs::platform
