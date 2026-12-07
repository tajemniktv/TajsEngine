#pragma once

#include "editor/workspace.h"
#include "engine/graphics/presentation/swap_chain.h"
#include "engine/platform/ui_automation.h"
#include "engine/platform/window.h"

namespace tajs::graphics {
class Device;
}

namespace tajs::editor {

enum class ToolRole { Document, Settings };

// The editor owns authoring and the graphics device. This window owns only its view and presentation resources.
struct ToolWindow {
    ToolWindow(HWND owner, graphics::Device& device, ToolRole role);

    ToolRole                             role;
    HostId                               host = main_document_host;
    platform::Window                     window;
    Workspace                            workspace;
    platform::UiAutomation               automation;
    std::unique_ptr<graphics::SwapChain> surface;
    std::uint64_t                        submission = 0;
    bool                                 ready = false;
    bool                                 dirty = true;
    bool                                 closing = false;
};

} // namespace tajs::editor
