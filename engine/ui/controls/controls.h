#pragma once

#include "engine/ui/text_edit.h"

#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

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
ButtonInsets style_button(Widget& widget, UiStyle const& style, ButtonStyle options = {});

// A control context owns the active text edit and slider gesture for one tree.
// Controls can be rebuilt freely while their stable widget IDs retain input.
class Controls {
public:
    using Invalidate = std::function<void(bool layout)>;
    using SetText = std::function<void(std::wstring)>;
    using SetNumber = std::function<void(float)>;

    // Live edits commit each valid change. Discarding restores their original value
    // before notifying cancel. Invalid text also cancels when editing ends.
    struct EditPolicy {
        std::function<bool(std::wstring_view)> validate;
        std::function<void(std::wstring_view)> preview;
        std::function<void()>                  cancel;
        bool                                   live = false;
        bool                                   commit_on_blur = true; // Clearing this discards edits when focus leaves.
    };

    // Bounds apply to both valid text and pointer adjustment. The step is per DIP;
    // the threshold separates a scrub from a click for text entry.
    struct NumericOptions {
        double                                                  minimum = -std::numeric_limits<float>::max();
        double                                                  maximum = std::numeric_limits<float>::max();
        double                                                  step = .01;
        float                                                   threshold = 5.F;
        std::optional<double>                                   initial{};
        std::function<std::optional<double>(std::wstring_view)> parse{};
        std::function<std::wstring(double)>                     format{};
    };

    struct Clipboard {
        std::function<std::wstring()>          read;
        std::function<bool(std::wstring_view)> write;
    };

    // A null style selects the default reference style.
    Controls(Tree& tree, std::shared_ptr<UiStyle const> style, Invalidate invalidate, Clipboard clipboard = {});
    Controls(Controls const&) = delete;
    Controls& operator=(Controls const&) = delete;

    void set_style(std::shared_ptr<UiStyle const> style);
    [[nodiscard]] UiStyle const& style() const noexcept { return *style_; }
    [[nodiscard]] std::shared_ptr<UiStyle const> const& shared_style() const noexcept { return style_; }
    [[nodiscard]] Theme const& theme() const noexcept { return style_->theme; }

    void bind_text(Widget& item, std::wstring value, SetText commit, bool live = false,
                   std::shared_ptr<UiStyle const> style_override = nullptr);
    void bind_text(Widget& item, std::wstring value, SetText commit, EditPolicy policy,
                   std::shared_ptr<UiStyle const> style_override = nullptr);
    // Scrubs preview formatted values and commit once on release. A null preview
    // clears the transient value on either release or cancellation.
    void bind_numeric(Widget& item, std::wstring value, NumericOptions options, SetText commit,
                      std::function<void(std::optional<std::wstring>)> preview = {},
                      std::shared_ptr<UiStyle const>                   style_override = nullptr);
    void bind_slider(Widget& item, float value, SetNumber commit, std::shared_ptr<UiStyle const> style_override = nullptr);
    void finish_edit(bool discard);
    void flush_edit();
    [[nodiscard]] bool editing(std::string_view id) const;
    [[nodiscard]] std::optional<Rect> text_caret() const;

    // Fixed-height virtual lists position their own rows. Measured lists build
    // their real rows in unscrolled coordinates, then apply the final extent.
    void bind_scroll_region(Widget& item, float& offset, float content_height);
    void bind_scroll_region(Widget& item, float& offset, float content_extent, Axis axis);
    void layout_scroll_content(Widget& item, float& offset, float content_height);
    void add_scrollbar(Widget& parent, std::string id, Rect area, float& offset, float content_height);

private:
    struct Edit : TextEdit {
        Edit(std::string name, std::string target, std::wstring value, SetText apply, EditPolicy options);

        std::string  id;
        std::string  target_id;
        std::wstring original;
        SetText      commit;
        EditPolicy   policy;
    };
    struct SliderEdit {
        std::string id;
        std::string target_id;
        float       pending;
    };
    struct NumericEdit {
        std::string id;
        std::string target_id;
        float       last_x;
        double      initial;
        double      pending;
        bool        active = false;
    };

    [[nodiscard]] bool matches_edit(Widget const& item) const noexcept;

    Tree&                          tree_;
    std::shared_ptr<UiStyle const> style_;
    Invalidate                     invalidate_;
    Clipboard                      clipboard_;
    std::optional<Edit>            edit_;
    std::optional<SliderEdit>      slide_;
    std::optional<NumericEdit>     number_;
};
} // namespace tajs::ui
