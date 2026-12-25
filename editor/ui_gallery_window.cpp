#include "editor/ui_gallery_window.h"

#include "editor/native_ui_host.h"
#include "editor/ui_script.h"
#include "editor/ui_theme.h"
#include "editor/window_chrome.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/texture_upload.h"
#include "engine/graphics/presentation/swap_chain.h"
#include "engine/platform/clipboard.h"
#include "engine/platform/drag_preview.h"
#include "engine/platform/window.h"
#include "engine/ui/d3d12_compositor.h"
#include "engine/ui/gallery_examples.h"
#include "engine/ui/windows_automation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
constexpr ui::TextureId    sample_texture = 1;
constexpr std::string_view panel_host = "panel";

graphics::SampledTexture make_sample_texture(graphics::Device& device) {
    constexpr std::size_t      size = 8;
    constexpr core::TextureMip mip{size, size, size * 4U, size, 0U};
    using Pixel = std::array<std::uint8_t, 4>;
    constexpr std::array                       colors{Pixel{35, 40, 67, 255}, Pixel{78, 64, 105, 255}, Pixel{50, 93, 105, 255}};
    std::array<std::uint8_t, size * size * 4U> bytes{};
    for (std::size_t y = 0; y < size; ++y) {
        for (std::size_t x = 0; x < size; ++x) {
            std::ranges::copy(colors[(x / 2U + y / 2U) % colors.size()], bytes.data() + (y * size + x) * 4U);
        }
    }
    graphics::SampledTextureUpload const request{DXGI_FORMAT_R8G8B8A8_UNORM, std::span(&mip, 1), bytes, L"Gallery sample",
                                                 graphics::MemorySubsystem::UserInterface};
    auto                                 textures = graphics::upload_sampled_textures(device, std::span(&request, 1));
    return std::move(textures.front());
}

class GalleryWindow : public NativeUiHost {
public:
    GalleryWindow(graphics::Device& device, std::wstring const& title, std::function<void()> close, HWND owner = nullptr)
        : NativeUiHost(device, owner, owner ? std::optional{SIZE{420, 235 + static_cast<LONG>(window_caption_height)}} : std::nullopt),
          gallery(editor_theme, clipboard(window), owner == nullptr) {
        window.title(title);
        gallery.set_caption(gallery.style().caption_height(window_caption_height),
                            [this, name = owner ? std::wstring{} : title](ui::Widget& root) {
                                add_window_caption(root, window, root.placement.width, name, gallery.style());
                            });
        bind_ui(
            [this]() -> ui::Tree& {
                auto const view = client();
                gallery.resize(view.dips(), view.dpi);
                return gallery.tree();
            },
            [this](ui::InputEvent const& event) { return gallery.input(event); }, [this] { return gallery.controls().text_caret(); }, {},
            [close = std::move(close)](UINT message, WPARAM, LPARAM) -> std::optional<LRESULT> {
                if (message == WM_CLOSE) {
                    close();
                    return 0;
                }
                return std::nullopt;
            });
        use_window_chrome();
    }

    bool present(graphics::Device& device, ui::D3D12Compositor& compositor, ui::ImageBinding const& image, bool force) {
        auto const view = client();
        auto const size = view.pixels;
        if (size.cx <= 0 || size.cy <= 0) {
            return false;
        }
        auto const width = static_cast<unsigned>(size.cx);
        auto const height = static_cast<unsigned>(size.cy);
        auto const dpi = view.dpi;
        if (sync_platform_typography()) {
            gallery.invalidate();
        }
        gallery.resize(view.dips(), dpi);
        bool const redraw = window.take_redraw();
        auto&      tree = gallery.tree();
        if (!force && !redraw && !ui::has(tree.dirty(), ui::Dirty::Present)) {
            return false;
        }
        publish_ui(tree);
        if (!device.try_resize_surface(*surface, width, height)) {
            tree.invalidate(ui::Dirty::Present);
            return false;
        }
        auto const& list = gallery.draw();
        auto&       commands = device.begin();
        try {
            auto const destination = device.begin_back_buffer(*surface);
            compositor.record(commands, destination, width, height, dpi, list, std::span(&image, 1));
            device.end_back_buffer();
            device.submit(*surface, true, true);
        } catch (...) {
            if (device.is_recording()) {
                device.cancel_recording();
            }
            throw;
        }
        tree.clear_dirty(ui::Dirty::Present);
        return true;
    }

    ui::Gallery gallery;
};

class GallerySession {
public:
    GallerySession(std::filesystem::path const& shaders, bool validation, bool scripted)
        : device_(validation), compositor_(device_, shaders), texture_(make_sample_texture(device_)),
          main_(device_, L"TajsUI Gallery", [this] { closed_ = true; }), scripted_(scripted) {
        ui::register_gallery_examples(main_.gallery, {.image = sample_texture,
                                                      .panel = panel_,
                                                      .detached = [this] { return static_cast<bool>(floating_); },
                                                      .detach =
                                                          [this](std::optional<ui::Point> point) {
                                                              pending_detach_ = true;
                                                              detach_at_ = point ? main_.window.screen_point(*point) : std::nullopt;
                                                          },
                                                      .preview_detach =
                                                          [this](std::optional<ui::Point> point) {
                                                              auto const screen = point ? main_.window.screen_point(*point) : std::nullopt;
                                                              if (screen) {
                                                                  preview_.follow(main_.window.handle(), *screen, L"Sample panel",
                                                                                  L"Float as a window", platform::DragPreviewKind::Float);
                                                              } else {
                                                                  preview_.hide();
                                                              }
                                                          }});
    }

    void run(std::filesystem::path const& script_path) {
        std::optional<UiScript> script;
        if (scripted_) {
            script.emplace(script_path);
        }
        main_.window.show(!scripted_);
        auto const    image = ui::ImageBinding{sample_texture, texture_.resource.Get(), texture_.srv_format};
        std::uint64_t presented = 0;
        while (main_.window.poll() && !closed_) {
            update_windows();
            auto*      active = script && script->host() == panel_host && floating_ ? floating_.get() : &main_;
            bool const primary = main_.present(device_, compositor_, image, script && active == &main_);
            bool const secondary = floating_ && floating_->present(device_, compositor_, image, script && active == floating_.get());
            if (!script) {
                platform::Window::wait_for_events();
                continue;
            }
            if (active == &main_ ? primary : secondary) {
                ++presented;
            }
            step_script(*script, *active, presented);
            if (script->done()) {
                return;
            }
        }
        if (script && !script->done()) {
            throw std::runtime_error("The Gallery closed before the UI script finished.");
        }
    }

private:
    void step_script(UiScript& script, GalleryWindow& active, std::uint64_t presented) {
        active.scripted_input = true;
        UiScriptState state{};
        state.presented = presented;
        state.window_handle = reinterpret_cast<std::uintptr_t>(active.window.handle());
        auto host_tree = [this](std::string_view name) -> ui::Tree* {
            if (name == "main") {
                return &main_.gallery.tree();
            }
            return name == panel_host && floating_ ? &floating_->gallery.tree() : nullptr;
        };
        auto close_host = [this](std::string_view name) {
            return name == panel_host && floating_ && PostMessageW(floating_->window.handle(), WM_CLOSE, 0, 0);
        };
        script.step(
            main_.gallery.tree(), state, {}, UiScript::Clock::now(), {}, {},
            [&active](ui::InputEvent const& event) { return active.gallery.input(event); }, host_tree, close_host);
    }

    [[nodiscard]] std::optional<ui::Rect> redock_bounds(ui::Point screen) {
        POINT const point{std::lround(screen.x), std::lround(screen.y)};
        if (GetAncestor(WindowFromPoint(point), GA_ROOT) != main_.window.handle()) {
            return std::nullopt;
        }
        auto const  local = main_.window.client_point(screen);
        auto const* tab = main_.gallery.find(ui::gallery_dock_target);
        auto const* clip = main_.gallery.find("gallery.scroll");
        if (!local || !tab || !clip) {
            return std::nullopt;
        }
        auto const bounds = ui::intersect(tab->bounds, clip->bounds);
        if (!bounds.contains(*local)) {
            return std::nullopt;
        }
        auto const begin = main_.window.screen_point({bounds.x, bounds.y});
        auto const end = main_.window.screen_point({bounds.right(), bounds.bottom()});
        if (!begin || !end) {
            return std::nullopt;
        }
        return ui::Rect{begin->x, begin->y, end->x - begin->x, end->y - begin->y};
    }

    void update_windows() {
        if (std::exchange(pending_redock_, false) && floating_) {
            preview_.hide();
            floating_.reset();
            main_.gallery.select("docking");
            main_.gallery.focus_next("dock.tab");
            main_.window.show(!scripted_);
        }
        if (std::exchange(pending_detach_, false) && !floating_) {
            floating_ = std::make_unique<GalleryWindow>(
                device_, L"Sample panel — TajsUI Gallery", [this] { pending_redock_ = true; }, main_.window.handle());
            ui::register_detached_gallery_panel(
                floating_->gallery, panel_, [this] { pending_redock_ = true; },
                [this](ui::Point point) {
                    auto const screen = floating_->window.screen_point(point);
                    return screen && redock_bounds(*screen);
                },
                [this](std::optional<ui::Point> point) {
                    auto const screen = point ? floating_->window.screen_point(*point) : std::nullopt;
                    if (auto const bounds = screen ? redock_bounds(*screen) : std::nullopt) {
                        preview_.target(main_.window.handle(), *bounds, L"Dock sample panel");
                    } else {
                        preview_.hide();
                    }
                });
            floating_->gallery.focus_next("dock.tab");
            if (auto const at = std::exchange(detach_at_, std::nullopt)) {
                floating_->window.place_near(*at);
            } else if (auto const anchor = main_.window.screen_point({310.F, 370.F})) {
                floating_->window.place_near(*anchor);
            }
            floating_->window.show(!scripted_);
            main_.gallery.invalidate();
        }
    }

    graphics::Device                       device_;
    ui::D3D12Compositor                    compositor_;
    graphics::SampledTexture               texture_;
    GalleryWindow                          main_;
    std::unique_ptr<GalleryWindow>         floating_;
    platform::DragPreview                  preview_;
    std::shared_ptr<ui::GalleryDockSample> panel_ = std::make_shared<ui::GalleryDockSample>();
    bool                                   scripted_;
    bool                                   closed_ = false;
    bool                                   pending_detach_ = false;
    bool                                   pending_redock_ = false;
    std::optional<ui::Point>               detach_at_;
};
} // namespace

void run_ui_gallery(std::filesystem::path const& shaders, bool validation, std::filesystem::path const& script_path) {
    GallerySession(shaders, validation, !script_path.empty()).run(script_path);
}
} // namespace tajs::editor
