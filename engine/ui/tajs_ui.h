#pragma once

#include "engine/core/input_event.h"
#include "engine/ui/semantics.h"
#include "engine/ui/typography.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::ui {
using core::Point;
using core::Rect;

struct Size {
    float width = 0;
    float height = 0;
    bool operator==(Size const&) const = default;
};

Rect intersect(Rect first, Rect second);

// Color components are display-encoded, with straight alpha. Rectangles and
// font sizes use device-independent pixels. Image UVs use normalized coordinates.
struct Color {
    float r = 0;
    float g = 0;
    float b = 0;
    float a = 1;
    bool operator==(Color const&) const = default;
};

constexpr Color rgb(std::uint32_t packed, float alpha = 1) {
    return {.r = static_cast<float>((packed >> 16) & 255) / 255,
            .g = static_cast<float>((packed >> 8) & 255) / 255,
            .b = static_cast<float>(packed & 255) / 255,
            .a = alpha};
}

using TextureId = std::uint64_t;

enum class DrawType { Rectangle, Image, Text };

struct DrawCommand {
    DrawType     type = DrawType::Rectangle;
    Rect         bounds{};
    Rect         clip{};
    Color        color{};
    TextureId    texture = 0;
    Rect         uv{.x = 0, .y = 0, .width = 1, .height = 1};
    std::wstring text{};
    TextRequest  text_request{};
    float        radius = 0;
    Color        stroke{.r = 0, .g = 0, .b = 0, .a = 0};
};

// Commands retain painter order. Backends can batch compatible adjacent items.
class DrawList {
public:
    void clear();
    void append(DrawList const& source, Rect destination);
    void push_clip(Rect bounds);
    void pop_clip();
    void rectangle(Rect bounds, Color color, float radius = 0, Color stroke = {.r = 0, .g = 0, .b = 0, .a = 0});
    void image(Rect bounds, TextureId texture, Rect uv = {.x = 0, .y = 0, .width = 1, .height = 1},
               Color color = {.r = 1, .g = 1, .b = 1, .a = 1}, float radius = 0);
    void text(Rect bounds, std::wstring_view text, StyleRef style, Color color, TextOverflow overflow = TextOverflow::Clip);
    void text(Rect bounds, std::wstring_view text, TextRequest request, Color color);
    void symbol(Rect bounds, wchar_t codepoint, float token_em_dip, Color color, std::wstring_view fallback_label = {});
    [[nodiscard]] std::span<DrawCommand const> commands() const { return commands_; }

private:
    [[nodiscard]] Rect clip() const;
    [[nodiscard]] bool visible(Rect bounds, Color color) const;

    std::vector<DrawCommand> commands_;
    std::vector<Rect>        clips_;
};

// Palette and corner radii remain constexpr-capable and separate from typography and density.
struct Theme {
    Color canvas = rgb(0x1a1a28);
    Color chrome = rgb(0x202030);
    Color panel = rgb(0x28293a);
    Color field = rgb(0x37384c);
    Color border = rgb(0x424358);
    Color selection = rgb(0x54476f);
    Color text = rgb(0xc6d0f5);
    Color muted = rgb(0xa5adce);
    Color accent = rgb(0xca9ee6);
    Color live = rgb(0x81c8be);
    Color warning = rgb(0xef9f76);
    Color disabled_text = rgb(0x777f9d);
    Color focus = rgb(0xca9ee6);
    Color modal_tint = rgb(0x101019, .72F);
    float control_radius = 7;
    float panel_radius = 9;
    bool operator==(Theme const&) const = default;
};

// Immutable host or subtree style snapshot combining palette, resolved text roles, and density metrics.
struct UiStyle {
    Theme                                 theme{};
    TypographyProfile                     profile{};
    Density                               density = Density::Standard;
    DensityMetrics                        metrics = density_metrics(Density::Standard);
    float                                 system_scale = 1.F;
    std::array<StyleRef, text_role_count> roles{};
    std::array<float, text_role_count>    line_heights{};

    [[nodiscard]] StyleRef const& role(TextRole r) const noexcept { return roles[static_cast<std::size_t>(r)]; }
    [[nodiscard]] float line_height(TextRole r) const noexcept { return line_heights[static_cast<std::size_t>(r)]; }
    [[nodiscard]] StyleRef icon(float token_em_dip, bool center = true) const;
    [[nodiscard]] StyleRef override_role(TextRole r, RoleOverride const& over) const;

    [[nodiscard]] float section_gap() const noexcept { return metrics.section_gap; }
    [[nodiscard]] float field_inset_x() const noexcept { return metrics.field_inset_x; }
    [[nodiscard]] Rect field_interior(Rect bounds) const noexcept;
    [[nodiscard]] float control_height() const noexcept;
    [[nodiscard]] float inspector_row_height() const noexcept;
    [[nodiscard]] float folder_row_height() const noexcept;
    [[nodiscard]] float caption_height(float nominal = 44.F) const noexcept;
};

[[nodiscard]] UiStyle make_ui_style(Theme const& theme = {}, TypographyProfile const& profile = {},
                                    std::optional<float> explicit_system_scale = std::nullopt);
[[nodiscard]] std::shared_ptr<UiStyle const> make_shared_ui_style(Theme const& theme = {}, TypographyProfile const& profile = {},
                                                                  std::optional<float> explicit_system_scale = std::nullopt);
[[nodiscard]] std::shared_ptr<UiStyle const> default_ui_style();

enum class Dirty : std::uint8_t { None = 0, Layout = 1, Paint = 2, Scene = 4, View = 8, Present = 16 };

constexpr Dirty operator|(Dirty first, Dirty second) {
    return static_cast<Dirty>(static_cast<std::uint8_t>(first) | static_cast<std::uint8_t>(second));
}

constexpr Dirty operator&(Dirty first, Dirty second) {
    return static_cast<Dirty>(static_cast<std::uint8_t>(first) & static_cast<std::uint8_t>(second));
}

constexpr bool has(Dirty value, Dirty category) { return (value & category) != Dirty::None; }

enum class Role {
    None,
    Window,
    Panel,
    Group,
    Label,
    Button,
    Toggle,
    TextField,
    Slider,
    Image,
    Tree,
    TreeItem,
    Grid,
    GridItem,
    TabList,
    Tab,
    Menu,
    MenuItem,
    Dialog,
    ScrollBar,
    Splitter,
    List,
    ListItem,
    Table,
    Row,
    Cell,
    Header
};

enum class Action {
    Activate,
    Focus,
    SetValue,
    Increment,
    Decrement,
    Expand,
    Collapse,
    ScrollIntoView,
    Toggle,
    Select,
    AddToSelection,
    RemoveFromSelection,
    Scroll,
    SetScrollPercent,
    SelectText,
    RevealText
};

enum class Layout { Absolute, Row, Column, Overlay, Grid, ScrollView, Splitter, DockPanel };

enum class Axis { Horizontal, Vertical };
[[nodiscard]] std::optional<Point> semantic_pair(std::wstring_view value);
[[nodiscard]] std::optional<Point> scroll_destination(ScrollSemantics const& scroll, Action action, std::wstring_view value);

enum class Dock { Left, Top, Right, Bottom, Fill };

struct Insets {
    float left = 0;
    float top = 0;
    float right = 0;
    float bottom = 0;

    static Insets all(float value) { return {.left = value, .top = value, .right = value, .bottom = value}; }
};

using core::InputEvent;
using core::InputType;
using core::PointerButton;
using core::Cursor;

enum class InputReply { Ignored, Handled, Capture, Release };
enum class VirtualItems { BeforeRealized, AfterRealized };

struct SemanticNode;

struct Widget {
    std::string                    id;          // Nonempty IDs must be unique within a tree.
    std::string                    target_id{}; // Optional logical item identity preventing recycled-row state transfer.
    Role                           role = Role::None;
    std::wstring                   label;
    std::wstring                   value;
    std::vector<Action>            actions;
    std::shared_ptr<UiStyle const> style{};
    StyleRef                       text_style{};

    bool     enabled = true;
    bool     visible = true;
    bool     focusable = false;
    bool     clip_children = false;
    bool     block_input = false;
    bool     preserve_focus_on_pointer_down = false;
    bool     focused = false;
    bool     hovered = false;
    bool     captured = false;
    bool     tab_stop = true;
    bool     trap_focus = false;
    bool     pointer_passthrough = false;
    bool     pointer_inside = false;
    bool     effectively_enabled = true;
    unsigned pressed_clicks = 0;
    Cursor   cursor = Cursor::Arrow;

    Layout   layout = Layout::Absolute;
    Axis     orientation = Axis::Vertical;
    Dock     dock = Dock::Fill;
    Rect     placement;
    Rect     bounds;
    Rect     visible_bounds;
    Size     min_size;
    Size     preferred_size;
    Size     max_size{.width = std::numeric_limits<float>::infinity(), .height = std::numeric_limits<float>::infinity()};
    Size     desired_size;
    Insets   padding;
    float    gap = 0;
    float    weight = 0;
    unsigned columns = 1;
    float    scroll_offset = 0;
    float    content_extent = 0;
    float    splitter_fraction = 0.5F;

    std::function<Size(Widget const&, Size)>                         on_measure;
    std::function<void(Widget&)>                                     on_arrange;
    std::function<void(Widget const&, DrawList&)>                    on_paint;
    std::function<InputReply(Widget&, InputEvent const&)>            on_input;
    std::function<bool(Widget&, Action, std::wstring_view)>          on_action;
    std::function<float(Widget&, Axis, float)>                       on_scroll;
    std::function<void(Widget const&, Semantics&, std::wstring&)>    on_inspect;
    std::function<bool(Widget const&, Rect)>                         on_reveal;
    std::function<void(VirtualItems, std::vector<SemanticNode>&)>    append_virtual_semantics;
    std::function<bool(std::string_view, Action, std::wstring_view)> on_virtual_action;
    Semantics                                                        semantics;
    std::vector<std::unique_ptr<Widget>>                             children;

    Widget& add(Widget child);
};

struct SemanticNode {
    std::string         id;
    std::string         parent_id;
    Role                role;
    std::wstring        label;
    std::wstring        value;
    Rect                bounds;
    bool                enabled;
    bool                focused;
    std::vector<Action> actions;
    Semantics           capabilities;
    std::string         target_id{};
};

// Installs standard pointer, keyboard, and semantic activation. The host
// supplies the widget's label, placement, and painting.
void bind_button(Widget& widget, std::function<void()> activate);

struct ClickPolicy {
    PointerButton button = PointerButton::Left;
    bool          activate_on_press = false;
    bool          double_on_press = false;
    bool          keyboard = true;
    bool          repeat = false;
};
using Click = std::function<void(InputEvent const&)>;
void bind_clickable(Widget& widget, Click activate, ClickPolicy policy = {}, Click double_click = {});

// Extend a clickable widget with a thresholded drag. Keep the gesture state at
// host scope so replacing the widget tree during the drag preserves capture.
struct PointerDrag {
    std::optional<Point> origin;
    bool                 active = false;
};

void bind_drag(Widget& widget, PointerDrag& state, std::function<void(std::optional<Point>)> hover, std::function<void(Point)> drop,
               float threshold = 5.F, Cursor cursor = Cursor::Grab);

// Route input and apply structural changes on the owning thread. Queue tree
// replacement from callbacks for the next host update, after input dispatch.
class Tree {
public:
    Tree();

    [[nodiscard]] Widget& root() { return root_; }
    [[nodiscard]] Widget const& root() const { return root_; }
    void replace(Widget root);
    [[nodiscard]] Widget* find(std::string_view id);
    [[nodiscard]] Widget const* find(std::string_view id) const;
    [[nodiscard]] Widget const* hit_test(Point point);

    void arrange(Rect viewport);
    void draw(DrawList& list) const;
    bool dispatch(InputEvent const& event);
    bool focus(std::string_view id);
    void cancel();

    [[nodiscard]] Widget* focused() { return find(focus_id_); }
    [[nodiscard]] Widget const* focused() const { return find(focus_id_); }
    [[nodiscard]] Widget* captured() { return find(capture_id_); }
    [[nodiscard]] Widget const* captured() const { return find(capture_id_); }
    [[nodiscard]] Widget* hovered() { return find(hover_id_); }
    [[nodiscard]] Widget const* hovered() const { return find(hover_id_); }
    [[nodiscard]] Point pointer_position() const { return pointer_; }
    [[nodiscard]] std::vector<SemanticNode> semantics() const;
    [[nodiscard]] Cursor cursor() const;
    bool perform(std::string_view id, Action action, std::wstring_view value = {});

    [[nodiscard]] Dirty dirty() const { return dirty_; }
    void invalidate(Dirty flags);
    void clear_dirty(Dirty flags);

private:
    using Route = std::vector<Widget*>;

    void set_hover(Widget* widget, Point position);
    void set_capture(Widget* widget);
    bool move_focus(bool reverse);
    void reveal_target(Route const& route);
    bool dispatch_route(Route const& route, InputEvent const& event);

    Widget               root_;
    Dirty                dirty_ = Dirty::Layout | Dirty::Paint | Dirty::Present;
    std::string          focus_id_;
    std::string          capture_id_;
    std::string          hover_id_;
    std::string          restore_focus_id_;
    std::string          fallback_focus_id_;
    PointerButton        capture_button_ = PointerButton::None;
    std::optional<float> splitter_origin_;
    unsigned             capture_clicks_ = 0;
    Point                pointer_;
};

struct IndexRange {
    std::size_t begin;
    std::size_t end;
};

// Half-open visible range for fixed-size rows, suitable for virtual lists or
// for grid rows. Only realize widgets within this range, using stable row IDs.
IndexRange visible_items(std::size_t count, float item_extent, float offset, float viewport_extent, std::size_t overscan = 1);
} // namespace tajs::ui
