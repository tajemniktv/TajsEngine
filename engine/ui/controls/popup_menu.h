#pragma once

#include "engine/ui/controls/controls.h"

namespace tajs::ui {
struct MenuItem {
    std::string                          id;
    std::wstring                         label;
    std::function<void()>                choose{};
    bool                                 enabled = true;
    std::wstring_view                    keywords{};
    std::wstring_view                    tooltip{};
    unsigned                             shortcut = 0;
    bool                                 shortcut_shift = false;
    std::vector<MenuItem>                children{};
    std::function<void(DrawList&, Rect)> thumbnail{};
    std::wstring_view                    section{};
    unsigned                             section_order = 0;
    bool                                 starred = false;
    std::function<void(bool)>            set_starred{};
    std::string                          target_id{};
};

// One popup owns its submenu stack, search, scroll and invoker focus.
// The host only assembles items and optionally styles the resulting rows.
class PopupMenu {
public:
    using StyleEntry = std::function<void(Widget&, MenuItem const&)>;

    PopupMenu(Tree& tree, Controls& controls, std::string& pending_focus, std::function<void()> invalidate);
    PopupMenu(PopupMenu const&) = delete;
    PopupMenu& operator=(PopupMenu const&) = delete;

    void open(std::string id, Rect anchor, std::vector<MenuItem> entries, bool searchable = false, std::function<void()> on_close = {},
              std::size_t preferred_rows = 0);
    void close();
    [[nodiscard]] bool open() const { return !id_.empty(); }
    void build(Widget& root, Size viewport, StyleEntry const& style_entry = {});
    bool input(InputEvent const& event);

private:
    void back();
    void select(MenuItem item);
    void reset_search();
    void focus_first();
    bool navigate(std::uint32_t key);
    [[nodiscard]] bool matches(MenuItem const& item) const;

    Tree&                              tree_;
    Controls&                          controls_;
    std::string&                       pending_focus_;
    std::function<void()>              invalidate_;
    std::function<void()>              on_close_;
    std::string                        id_;
    std::string                        invoker_;
    Rect                               anchor_{};
    std::wstring                       search_;
    float                              offset_ = 0.0F;
    bool                               searchable_ = false;
    std::size_t                        preferred_rows_ = 0;
    std::vector<MenuItem>              entries_;
    std::vector<std::vector<MenuItem>> ancestors_;
};
} // namespace tajs::ui
