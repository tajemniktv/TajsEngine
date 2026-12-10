#pragma once

#include "engine/ui/text_edit.h"

namespace tajs::ui {
[[nodiscard]] Widget control_widget(std::string id, Role role, Rect placement, std::wstring label = {});

struct ButtonStyle {
    bool    active = false;
    bool    quiet = false;
    bool    icon_only = false;
    wchar_t icon = L'\0';
    wchar_t disclosure = L'\0';
};

struct ButtonInsets {
    float left;
    float right;
};

// Use the same painter for ordinary buttons, toggles, tabs and icon buttons.
ButtonInsets style_button(Widget& widget, Theme const& theme, ButtonStyle style = {});

// A control context owns the active text edit and slider gesture for one tree.
// Controls can be rebuilt freely while their stable widget IDs retain input.
class Controls {
public:
    using Invalidate = std::function<void(bool layout)>;
    using SetText = std::function<void(std::wstring)>;
    using SetNumber = std::function<void(float)>;

    struct Clipboard {
        std::function<std::wstring()>          read;
        std::function<bool(std::wstring_view)> write;
    };

    Controls(Tree& tree, Theme theme, Invalidate invalidate, Clipboard clipboard = {});
    Controls(Controls const&) = delete;
    Controls& operator=(Controls const&) = delete;

    void bind_text(Widget& item, std::wstring value, SetText commit, bool live = false);
    void bind_slider(Widget& item, float value, SetNumber commit);
    void finish_edit(bool discard);
    void flush_edit();
    [[nodiscard]] bool editing(std::string_view id) const;
    [[nodiscard]] std::optional<Rect> text_caret() const;

    // Fixed-height virtual lists position their own rows. Measured lists build
    // their real rows in unscrolled coordinates, then apply the final extent.
    void bind_scroll_region(Widget& item, float& offset, float content_height);
    void layout_scroll_content(Widget& item, float& offset, float content_height);
    void add_scrollbar(Widget& parent, std::string id, Rect area, float& offset, float content_height);

    [[nodiscard]] Theme const& theme() const { return theme_; }

private:
    struct Edit : TextEdit {
        Edit(std::string name, std::wstring value, SetText apply);

        std::string  id;
        std::wstring original;
        SetText      commit;
    };
    struct SliderEdit {
        std::string id;
        float       pending;
    };

    Tree&                     tree_;
    Theme                     theme_;
    Invalidate                invalidate_;
    Clipboard                 clipboard_;
    std::optional<Edit>       edit_;
    std::optional<SliderEdit> slide_;
};
} // namespace tajs::ui
