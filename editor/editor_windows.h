#pragma once

#include "editor/workspace.h"
#include "engine/graphics/presentation/swap_chain.h"
#include "engine/platform/window.h"
#include "engine/platform/drag_preview.h"
#include "engine/ui/windows_automation.h"
#include "engine/renderer/diagnostics/completed_frame.h"

#include <chrono>

namespace tajs::graphics {
class Device;
}
namespace tajs::ui {
class D3D12Compositor;
struct ImageBinding;
}

namespace tajs::editor {
class AssetThumbnails;

enum class WindowRole { Main, Document, Panel };

struct WindowExtent {
    SIZE  client{};
    SIZE  viewport{};
    float dpi = 1.0F;
};

struct FrameGenerationPresentation {
    graphics::FrameGenerationInput input;
    ID3D12Resource*                scene = nullptr;
    ID3D12Resource*                overlay = nullptr;
};

class EditorWindow {
public:
    using Clock = std::chrono::steady_clock;

    EditorWindow(graphics::Device& device, WindowRole role, HostId host, HWND owner = nullptr);
    [[nodiscard]] WindowExtent measure();
    void set_file_import_handler(std::function<void(std::vector<std::filesystem::path>)> handler);
    void update_dirty();
    void set_frame_limit(unsigned limit);
    void present(graphics::Device& device, ui::D3D12Compositor& compositor, AssetThumbnails& thumbnails,
                 ID3D12GraphicsCommandList& commands, WindowExtent const& extent, std::vector<ui::ImageBinding>& images, bool vsync,
                 bool rendered_scene, Clock::time_point start, FrameGenerationPresentation const* generation = nullptr);

    WindowRole const                     role;
    HostId const                         host;
    platform::Window                     window;
    Workspace                            workspace;
    ui::UiAutomation                     automation;
    std::unique_ptr<graphics::SwapChain> surface;
    std::uint64_t                        submission = 0;
    Clock::time_point                    next_frame{}, last_present{};
    HANDLE                               ready_event = nullptr;
    double                               present_seconds = 0.0;
    bool                                 viewport_pending = false;
    bool                                 viewport_waits_for_ui = false;
    bool                                 dirty = true;
    bool                                 closing = false;
    std::optional<DockPanel>             panel;
    HostId                               panel_source = main_document_host;
    renderer::RenderDiagnosticContext    diagnostic_context;
    std::uint64_t                        scene_renderer_id = 0;
    std::uint64_t                        scene_image_id = 0;
    std::uint64_t                        last_presented_image_id = 0;

private:
    friend class EditorWindows;
    [[nodiscard]] ui::Point dip_point(POINT point) const;
    unsigned    frame_limit_ = 0;
    std::string frame_generation_diagnostic_;
};

// Owns the main host and secondary hosts until their presentation submissions retire.
class EditorWindows {
public:
    explicit EditorWindows(graphics::Device& device);

    [[nodiscard]] EditorWindow& main() { return main_; }
    [[nodiscard]] EditorWindow const& main() const { return main_; }
    [[nodiscard]] EditorWindow* secondary(HostId host) const;
    [[nodiscard]] std::span<std::unique_ptr<EditorWindow> const> secondary() const { return secondary_; }
    [[nodiscard]] std::unique_ptr<EditorWindow> create(WindowRole role);
    EditorWindow& adopt(std::unique_ptr<EditorWindow> window);
    void route_asset_drag(EditorWindow& source, ContentEntry const& entry, ui::Point point, AssetDragPhase phase);
    void preview_window_drag(EditorWindow const& source, std::optional<core::Point> screen);
    bool preview_tab_drag(EditorWindow const& source, std::optional<core::Point> screen, std::wstring_view title, std::wstring_view action,
                          bool floating);
    [[nodiscard]] bool document_dock_target(core::Point screen);
    void retire(EditorWindow& window);
    void collect();

private:
    void clear_asset_drag();
    [[nodiscard]] EditorWindow* window_at(core::Point screen);

    graphics::Device&                          device_;
    EditorWindow                               main_;
    std::vector<std::unique_ptr<EditorWindow>> secondary_;
    HostId                                     next_host_ = 1;
    std::optional<HostId>                      asset_drag_host_;
    platform::DragPreview                      drag_preview_;
    platform::DragPreview                      dock_preview_;
};
} // namespace tajs::editor
