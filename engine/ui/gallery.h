#pragma once

#include "engine/ui/controls/popup_menu.h"

namespace tajs::ui {
class Gallery;

struct GalleryStory {
    std::string                                      id;
    std::wstring                                     title;
    std::wstring                                     coverage;
    float                                            minimum_height = 0.F;
    std::function<void(Gallery&, Widget&)>           build;
    std::function<void(Gallery&, Widget&)>           overlay{};
    std::function<bool(Gallery&, InputEvent const&)> shortcut{};
};

// The catalog and retained demo tree are independent of the window and renderer.
// Register stories once. Keep example state in the builder's owner across rebuilds.
class Gallery {
public:
    explicit Gallery(Theme theme = {}, Controls::Clipboard clipboard = {}, bool catalog = true);
    Gallery(Gallery const&) = delete;
    Gallery& operator=(Gallery const&) = delete;

    void add(GalleryStory story);
    bool select(std::string_view id);
    void resize(Size viewport, float dpi);
    void set_caption(float height, std::function<void(Widget&)> build);
    void invalidate();
    void focus_next(std::string id);
    bool input(InputEvent const& event);
    [[nodiscard]] bool captured() const { return tree_.captured() != nullptr; }
    [[nodiscard]] Widget const* find(std::string_view id) const { return tree_.find(id); }
    [[nodiscard]] Tree& tree();
    // Builders may bind callbacks to the retained tree while layout is in progress.
    [[nodiscard]] Tree& event_tree() { return tree_; }
    [[nodiscard]] DrawList const& draw();
    [[nodiscard]] Controls& controls() { return controls_; }
    [[nodiscard]] PopupMenu& menu() { return menu_; }
    [[nodiscard]] UiStyle const& style() const { return controls_.style(); }
    [[nodiscard]] std::shared_ptr<UiStyle const> const& shared_style() const { return controls_.shared_style(); }
    [[nodiscard]] Theme const& theme() const { return controls_.theme(); }
    [[nodiscard]] Size viewport() const { return viewport_; }
    [[nodiscard]] float dpi() const { return dpi_; }

    Widget& label(Widget& parent, std::string id, Rect area, std::wstring text, bool heading = false,
                  std::shared_ptr<UiStyle const> style_override = nullptr) const;
    Widget& button(Widget& parent, std::string id, Rect area, std::wstring title, std::function<void()> invoke, ButtonStyle style = {},
                   bool enabled = true, Role role = Role::Button, std::wstring value = {},
                   std::shared_ptr<UiStyle const> style_override = nullptr) const;

private:
    void arrange();

    Tree                         tree_;
    Controls                     controls_;
    std::string                  pending_focus_;
    PopupMenu                    menu_;
    DrawList                     draw_;
    std::vector<GalleryStory>    stories_;
    std::optional<std::size_t>   selected_;
    Size                         viewport_;
    float                        dpi_ = 1.F;
    float                        scroll_ = 0.F;
    float                        catalog_scroll_ = 0.F;
    float                        caption_height_ = 0.F;
    std::function<void(Widget&)> caption_;
    bool                         catalog_;
    bool                         rebuild_ = true;
};
} // namespace tajs::ui
