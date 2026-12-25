#pragma once

#include "engine/graphics/presentation/swap_chain.h"
#include "engine/platform/window.h"
#include "engine/ui/controls/controls.h"
#include "engine/ui/windows_automation.h"

namespace tajs::graphics {
class Device;
}

namespace tajs::editor {
struct UiClient {
    SIZE  pixels{};
    float dpi = 1.F;
    [[nodiscard]] ui::Size dips() const { return {static_cast<float>(pixels.cx) / dpi, static_cast<float>(pixels.cy) / dpi}; }
};

// Native lifetime, capture, input, and automation are shared by project windows
// and UI-only tools. The caller schedules its own scene and presentation work.
class NativeUiHost {
public:
    using TreeQuery = std::function<ui::Tree&()>;
    using HitQuery = std::function<bool(ui::Point)>;

    explicit NativeUiHost(HWND owner);
    NativeUiHost(graphics::Device& device, HWND owner, std::optional<SIZE> initial_size = {});
    ~NativeUiHost();
    void bind_ui(TreeQuery tree, platform::Window::UiHandler input, platform::Window::CaretQuery caret, HitQuery viewport = {},
                 platform::Window::Handler handler = {});
    void use_window_chrome();
    void publish_ui(ui::Tree const& tree);
    bool sync_platform_typography();
    [[nodiscard]] UiClient client() const;
    [[nodiscard]] ui::Point dip_point(POINT point) const;
    [[nodiscard]] static ui::Controls::Clipboard clipboard(platform::Window& window);

    platform::Window                     window;
    ui::UiAutomation                     automation;
    std::unique_ptr<graphics::SwapChain> surface;
    bool                                 scripted_input = false;

private:
    TreeQuery tree_;
};
} // namespace tajs::editor
