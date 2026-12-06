#pragma once

#include "editor/workspace.h"
#include "engine/graphics/presentation/swap_chain.h"
#include "engine/platform/ui_automation.h"
#include "engine/platform/window.h"

namespace tajs::graphics {
class Device;
}

namespace tajs::editor {

// The editor owns authoring and the graphics device. This window owns only its view and presentation resources.
struct AssetDocumentWindow {
    AssetDocumentWindow(HWND owner, graphics::Device& device, assets::AssetId asset_id);

    assets::AssetId                      asset;
    platform::Window                     window;
    Workspace                            workspace;
    platform::UiAutomation               automation;
    std::unique_ptr<graphics::SwapChain> surface;
    std::vector<Event>                   shortcut_events;
    std::uint64_t                        submission = 0;
    bool                                 ready = false;
    bool                                 dirty = true;
    bool                                 closing = false;
};

} // namespace tajs::editor
