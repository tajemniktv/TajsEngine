#pragma once

#include "editor/workspace.h"
#include "engine/graphics/presentation/swap_chain.h"
#include "engine/ui/windows_automation.h"
#include "engine/platform/window.h"

#include <chrono>

namespace tajs::graphics {
class Device;
}

namespace tajs::editor {

enum class ToolRole { Document, Preferences };

// The editor owns authoring and the graphics device. This window owns only its view and presentation resources.
struct ToolWindow {
    ToolWindow(HWND owner, graphics::Device& device, ToolRole role);

    ToolRole                              role;
    HostId                                host = main_document_host;
    platform::Window                      window;
    Workspace                             workspace;
    ui::UiAutomation                      automation;
    std::unique_ptr<graphics::SwapChain>  surface;
    std::uint64_t                         submission = 0;
    std::chrono::steady_clock::time_point next_frame{};
    unsigned                              frame_limit = 0;
    bool                                  viewport_pending = false;
    bool                                  viewport_waits_for_ui = false;
    bool                                  ready = false;
    bool                                  dirty = true;
    bool                                  closing = false;
};

} // namespace tajs::editor
