#include "tests/support/environment.h"
#include "engine/ui/controls/containers.h"
#include "engine/ui/controls/collection.h"
#include "engine/ui/controls/popup_menu.h"
#include "engine/ui/controls/review.h"
#include "engine/ui/dwrite_catalog.h"
#include "engine/ui/glyph_atlas.h"
#include "engine/ui/controls/inspection.h"
#include "engine/ui/tajs_ui.h"
#include "engine/ui/text_edit.h"
#include "engine/ui/text_layout.h"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace tajs::ui;

void expect(bool accepted, const char* check) {
    if (!accepted) {
        throw std::runtime_error(check);
    }
}

Widget node(std::string id, Rect placement = {}) {
    Widget widget;
    widget.id = std::move(id);
    widget.placement = placement;
    return widget;
}

InputEvent mouse(InputType type, float x, float y, PointerButton button = PointerButton::None) {
    return {.type = type, .position = {x, y}, .button = button};
}

void draw_list() {
    DrawList list;
    list.push_clip({10, 10, 100, 100});
    list.push_clip({50, 60, 90, 80});
    list.rectangle({0, 0, 30, 30}, rgb(0xffffff));
    list.image({20, 40, 100, 100}, 42, {0.25f, 0, 0.5f, 1}, rgb(0xffffff), 8);
    RoleOverride const surface_override{.weight = 600U};
    auto const         surface_style = resolve_text_style(TextRole::Body, {}, nullptr, &surface_override);
    list.text({18, 70, 80, 20}, L"Surface", surface_style, rgb(0xccaaff), TextOverflow::Ellipsis);
    list.pop_clip();
    const auto stroke = rgb(0xcaaaef, 0.75f);
    list.rectangle({10, 10, 20, 20}, rgb(0xffffff, 0), 9, stroke);
    const auto commands = list.commands();
    expect(commands.size() == 3, "only visible draw commands survive clipping");
    expect(commands[0].type == DrawType::Image && commands[0].texture == 42 && commands[0].bounds == Rect{20, 40, 100, 100} &&
               commands[0].clip == Rect{50, 60, 60, 50} && commands[0].uv == Rect{0.25f, 0, 0.5f, 1} && commands[0].radius == 8,
           "clip preserves rounded image mapping");
    expect(commands[1].type == DrawType::Text && commands[1].text == L"Surface" && commands[1].text_request.style &&
               commands[1].text_request.style->effective_weight >= 600U && commands[1].text_request.overflow == TextOverflow::Ellipsis,
           "text owns the text run, resolved style and overflow policy");
    expect(commands[2].clip == Rect{10, 10, 100, 100}, "popping a clip restores the parent clip");
    expect(commands[2].radius == 9 && commands[2].stroke == stroke && commands[2].color.a == 0,
           "a stroke remains visible and independently colored over a transparent fill");

    // An embedded HUD must keep its own clip inside both the viewport and
    // the containing window clip. The immutable source may be reused later.
    DrawList host;
    host.push_clip({170, 100, 80, 40});
    host.append(list, {100, 40, 90, 90});
    auto embedded = host.commands();
    expect(embedded.size() == 2 && embedded[0].bounds == Rect{120, 80, 100, 100} && embedded[0].clip == Rect{170, 100, 20, 30} &&
               embedded[1].text == L"Surface" && commands[0].bounds == Rect{20, 40, 100, 100},
           "nested drawing translates geometry, preserves order and clips overhangs");
}

void draw_list_rejects_invalid_geometry() {
    DrawList    list;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();
    const float maximum = std::numeric_limits<float>::max();
    const Rect  bounds{10, 10, 20, 20};
    const auto  white = rgb(0xffffff);
    list.push_clip({0, 0, 100, 100});
    list.rectangle({nan, 10, 20, 20}, white);
    list.rectangle({maximum, 10, maximum, 20}, white);
    list.image(bounds, 42, {0, 0, infinity, 1});
    DrawList valid;
    valid.rectangle(bounds, white);
    list.append(valid, {0, 0, nan, 100});
    auto invalid_style = std::make_shared<ResolvedTextStyle>(*resolve_text_style(TextRole::Body));
    invalid_style->effective_em_dip = infinity;
    list.text(bounds, L"Invalid size", invalid_style, white);
    list.push_clip({nan, 0, 100, 100});
    list.push_clip(bounds);
    list.rectangle(bounds, white);
    expect(list.commands().empty(), "invalid geometry and nested invalid clips do not emit draw commands");
    list.pop_clip();
    list.pop_clip();
    list.rectangle(bounds, white, nan);
    expect(list.commands().size() == 1 && list.commands().front().radius == 0 && list.commands().front().clip == Rect{0, 0, 100, 100},
           "popping an invalid clip restores the surrounding clip");
}

void text_editing() {
    auto const     control_style = resolve_text_style(TextRole::Control);
    const TextLine proportional(L"Wi", 26, control_style);
    const float    wide = proportional.caret(1).x;
    const float    narrow = proportional.caret(2).x - wide;
    expect(wide > narrow * 2, "DirectWrite resolves proportional caret advances");
    expect(proportional.hit(wide * .8f, 13) == 1, "mouse position hits the trailing half of a wide glyph");
    const auto ranges = proportional.selection(0, 1);
    expect(ranges.size() == 1 && std::abs(ranges[0].width - wide) < 1, "selection follows shaped geometry");
    const TextLine complex(L"a\u0301\U0001f680z", 26, control_style);
    expect(complex.next(0) == 2 && complex.next(2) == 4 && complex.previous(4) == 2,
           "navigation preserves combining marks and surrogate pairs");
    TextEdit draft(L"wide selection");
    draft.anchor = 0;
    draft.composition = L"\u65e5\u672c";
    draft.composition_caret = 1;
    expect(draft.display() == L"\u65e5\u672c" && draft.display_caret() == 1 && draft.text == L"wide selection",
           "IME composition is a preview of the replacement");
    draft.composition.clear();
    draft.checkpoint();
    draft.replace(L"\u65e5\u672c");
    expect(draft.restore(false) && draft.text == L"wide selection", "one undo restores the committed selection");
    expect(draft.restore(true) && draft.text == L"\u65e5\u672c", "one redo reapplies the composed string");
    TextEdit   long_line(L"WWWWWWWWWWWWWWWW");
    const Rect field{0, 0, 60, 26};
    long_line.reveal(field, control_style);
    expect(long_line.scroll > 0 && long_line.caret_bounds(field, control_style).x < field.right(),
           "single-line scrolling keeps the caret in view");
}

void text_layout_rejects_invalid_scale() {
    GlyphAtlas                         atlas;
    std::vector<GlyphAtlas::GlyphQuad> quads;
    auto const                         valid_style = resolve_text_style(TextRole::Body);
    const DrawCommand                  text{.type = DrawType::Text,
                                            .bounds = {0, 0, 100, 30},
                                            .clip = {0, 0, 100, 30},
                                            .color = rgb(0xffffff),
                                            .text = L"A",
                                            .text_request = {.style = valid_style}};
    auto const                         before = text_layout_stats();
    for (const float invalid : {-1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -1.0f}) {
        bool rejected_font_size = false;
        try {
            auto bad = std::make_shared<ResolvedTextStyle>(*valid_style);
            bad->effective_em_dip = invalid;
            static_cast<void>(text_layout(L"A", {100, 30}, bad));
        } catch (const std::invalid_argument&) {
            rejected_font_size = true;
        }
        expect(rejected_font_size, "An invalid font size is rejected on every attempt");

        bool rejected_dpi = false;
        try {
            atlas.shape(text, invalid, quads);
        } catch (const std::invalid_argument&) {
            rejected_dpi = true;
        }
        expect(rejected_dpi && atlas.glyph_count() == 0, "An invalid DPI cannot populate the glyph cache");
    }
    expect(text_layout_stats().retained_layouts == before.retained_layouts, "Rejected invalid styles must not enter the layout cache");
    atlas.shape(text, 1.0f, quads);
    expect(quads.size() == 1 && atlas.glyph_count() == 1, "Valid text still populates the glyph cache");
}

void layout_and_scroll() {
    Tree tree;
    auto root = node("workspace");
    root.layout = Layout::DockPanel;
    root.padding = Insets::all(4);
    root.gap = 6;
    auto bar = node("toolbar");
    bar.layout = Layout::Row;
    bar.dock = Dock::Top;
    bar.preferred_size = {200, 30};
    bar.gap = 4;
    auto a = node("a");
    a.preferred_size = {40, 20};
    a.max_size.width = 60;
    a.weight = 1;
    auto b = node("b");
    b.preferred_size = {50, 20};
    b.weight = 2;
    bar.add(std::move(a));
    bar.add(std::move(b));
    root.add(std::move(bar));
    auto scroll = node("scroll");
    scroll.layout = Layout::ScrollView;
    for (int i = 0; i < 5; ++i) {
        auto row = node("row-" + std::to_string(i));
        row.role = Role::TreeItem;
        row.focusable = true;
        row.preferred_size.height = 40;
        row.actions = {Action::ScrollIntoView};
        scroll.add(std::move(row));
    }
    root.add(std::move(scroll));
    tree.replace(std::move(root));
    tree.arrange({0, 0, 240, 120});
    expect(tree.find("a")->bounds == Rect{4, 4, 60, 30}, "row caps weighted track at maximum");
    expect(tree.find("b")->bounds == Rect{68, 4, 168, 30}, "row redistributes a capped track's remaining space");
    expect(tree.find("scroll")->bounds == Rect{4, 40, 232, 76}, "dock fills remaining area");
    expect(tree.dispatch({.type = InputType::Wheel, .position = {60, 75}, .wheel = -1}), "wheel reaches scroll view");
    expect(has(tree.dirty(), Dirty::Layout) && !has(tree.dirty(), Dirty::Scene | Dirty::View),
           "a scroll only invalidates layout and presentation");
    tree.arrange({0, 0, 240, 120});
    expect(tree.find("row-1")->bounds.y == 38, "scroll offset shifts virtual content origin");
    expect(tree.perform("row-4", Action::ScrollIntoView), "semantic scroll request accepted");
    expect(tree.find("row-4")->bounds.bottom() == 116, "semantic scroll reveals previously clipped row");
    expect(tree.perform("row-0", Action::Focus) && tree.find("row-0")->bounds.y == 40, "focusing a clipped row reveals it");

    const auto visible = visible_items(100000, 20, 401.0f, 46.0f, 1);
    expect(visible.begin == 19 && visible.end == 24, "overscan only realizes nearby rows");
    const auto end = visible_items(30, 20, 591.0f, 80.0f);
    expect(end.begin == 28 && end.end == 30, "virtual range clamps at the end");
}

void pointer_and_semantics() {
    int        edit_count = 0;
    int        cancel_count = 0;
    int        commit_count = 0;
    const auto workspace = [&](bool modal) {
        auto root = node("workspace");
        auto slider = node("selected-surface.roughness", {10, 10, 100, 30});
        slider.role = Role::Slider;
        slider.label = L"Roughness";
        slider.value = L"0.6";
        slider.focusable = true;
        slider.actions = {Action::SetValue};
        slider.on_input = [&](Widget&, const InputEvent& event) {
            if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
                return InputReply::Capture;
            }
            if (event.type == InputType::PointerCancel) {
                ++cancel_count;
                return InputReply::Release;
            }
            if (event.type == InputType::PointerUp && event.button == PointerButton::Left) {
                ++commit_count;
                return InputReply::Release;
            }
            return InputReply::Ignored;
        };
        slider.on_action = [&](Widget& widget, Action action, std::wstring_view value) {
            if (action != Action::SetValue || value != L"0.3") {
                return false;
            }
            widget.value = value;
            ++edit_count;
            return true;
        };
        root.add(std::move(slider));
        auto button = node("other", {20, 70, 100, 30});
        button.focusable = true;
        button.role = Role::Button;
        root.add(std::move(button));
        if (modal) {
            auto backdrop = node("modal", {0, 0, 200, 200});
            backdrop.block_input = true;
            root.add(std::move(backdrop));
        }
        return root;
    };
    Tree tree;
    tree.replace(workspace(false));
    tree.arrange({0, 0, 200, 200});
    tree.clear_dirty(Dirty::Paint | Dirty::Present);
    expect(tree.dispatch(mouse(InputType::PointerDown, 30, 20, PointerButton::Left)) && tree.captured() &&
               tree.focused() == tree.captured(),
           "pointer capture belongs to focused slider");
    expect(!has(tree.dirty(), Dirty::Layout | Dirty::Scene | Dirty::View) && has(tree.dirty(), Dirty::Paint | Dirty::Present),
           "capture only invalidates paint and present");
    tree.replace(workspace(false));
    tree.arrange({0, 0, 200, 200});
    expect(tree.captured() && tree.captured()->captured && tree.focused()->focused, "capture and focus follow stable identity");
    tree.dispatch(mouse(InputType::PointerUp, 150, 175, PointerButton::Right));
    expect(tree.captured() && commit_count == 0, "unrelated mouse release keeps drag active");
    tree.dispatch(mouse(InputType::PointerUp, 150, 175, PointerButton::Left));
    expect(!tree.captured() && commit_count == 1, "matching release outside the control commits once");
    tree.dispatch(mouse(InputType::PointerDown, 30, 20, PointerButton::Left));
    expect(tree.dispatch({.type = InputType::KeyDown, .key = 0x1b}) && cancel_count == 1 && !tree.captured(),
           "Escape cancels captured drag");
    expect(tree.dispatch({.type = InputType::KeyDown, .key = 0x09}) && tree.focused()->id == "other",
           "Tab navigates the retained focus order");
    expect(!tree.perform("selected-surface.roughness", Action::SetValue, L"invalid") && edit_count == 0,
           "invalid semantic action is rejected by widget");
    expect(tree.perform("selected-surface.roughness", Action::SetValue, L"0.3") && edit_count == 1,
           "valid semantic action invokes the bound control exactly once");
    const auto nodes = tree.semantics();
    expect(nodes[1].role == Role::Slider && nodes[1].parent_id == "workspace" && nodes[1].value == L"0.3" &&
               nodes[1].bounds == Rect{10, 10, 100, 30} && nodes[1].enabled,
           "semantic snapshot describes live control");
    tree.replace(workspace(true));
    tree.arrange({0, 0, 200, 200});
    expect(tree.dispatch(mouse(InputType::PointerDown, 30, 20, PointerButton::Left)) && !tree.captured(),
           "a topmost modal backdrop prevents click-through");
    tree.replace(workspace(false));
    tree.arrange({0, 0, 200, 200});
    tree.dispatch(mouse(InputType::PointerDown, 30, 20, PointerButton::Left));
    tree.replace(node("workspace"));
    expect(cancel_count == 2 && !tree.captured() && !tree.focused(), "removing an active widget cancels capture and clears focus");
}

void splitter_and_grid() {
    Tree tree;
    auto root = node("split");
    root.layout = Layout::Splitter;
    root.orientation = Axis::Horizontal;
    root.gap = 6;
    auto grid = node("grid");
    grid.layout = Layout::Grid;
    grid.columns = 2;
    grid.gap = 4;
    grid.add(node("cell-0"));
    grid.add(node("cell-1"));
    grid.add(node("cell-2"));
    root.add(std::move(grid));
    root.add(node("trailing"));
    tree.replace(std::move(root));
    tree.arrange({0, 0, 206, 104});
    expect(tree.find("cell-2")->bounds == Rect{0, 54, 48, 50}, "grid lays out incomplete final row");
    expect(tree.dispatch(mouse(InputType::PointerDown, 103, 40, PointerButton::Left)), "splitter handle captures");
    tree.dispatch(mouse(InputType::PointerMove, 143, 40));
    tree.arrange({0, 0, 206, 104});
    expect(std::abs(tree.find("grid")->bounds.width - 140.0f) < 0.01f, "splitter reflows the grid");
    tree.cancel();
    tree.arrange({0, 0, 206, 104});
    expect(tree.find("grid")->bounds.width == 100.0f, "splitter cancel restores its initial layout");
}

void text_overflow_and_drag() {
    auto const              control_style = resolve_text_style(TextRole::Control);
    std::wstring_view const label = L"Project material with a long descriptive name";
    auto const              clip = measure_text(label, 90.0F, control_style, TextOverflow::Clip);
    auto const              wrap = measure_text(label, 90.0F, control_style, TextOverflow::Wrap);
    expect(clip.width > 90.0F && wrap.width <= 90.0F && wrap.height > clip.height * 2.0F,
           "wrapped measurement uses its width while editable lines stay single-line");
    auto const                                  trimmed = text_layout(label, {90.0F, 22.0F}, control_style, TextOverflow::Ellipsis);
    DWRITE_TRIMMING                             trimming{};
    Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
    expect(SUCCEEDED(trimmed->GetTrimming(&trimming, ellipsis.GetAddressOf())) && ellipsis &&
               trimming.granularity == DWRITE_TRIMMING_GRANULARITY_CHARACTER,
           "single-line labels shape a native ellipsis");

    PointerDrag          gesture;
    unsigned             clicks = 0U;
    std::optional<Point> highlight;
    std::optional<Point> placed;
    auto const           workspace = [&] {
        auto root = node("workspace");
        auto tab = node("asset.tab", {10, 10, 100, 24});
        bind_button(tab, [&] { ++clicks; });
        bind_drag(tab, gesture, [&](std::optional<Point> point) { highlight = point; }, [&](Point point) { placed = point; });
        root.add(std::move(tab));
        return root;
    };
    Tree tree;
    tree.replace(workspace());
    tree.arrange({0, 0, 300, 200});
    tree.dispatch(mouse(InputType::PointerDown, 20, 20, PointerButton::Left));
    tree.dispatch(mouse(InputType::PointerMove, 22, 20));
    tree.dispatch(mouse(InputType::PointerUp, 22, 20, PointerButton::Left));
    expect(clicks == 1 && !placed && !highlight, "subthreshold motion remains an ordinary click");

    tree.dispatch(mouse(InputType::PointerDown, 20, 20, PointerButton::Left));
    tree.dispatch(mouse(InputType::PointerMove, 142, 32));
    expect(highlight == Point{142, 32}, "drag exposes a prospective target before release");
    tree.replace(workspace());
    tree.arrange({0, 0, 300, 200});
    tree.dispatch(mouse(InputType::PointerUp, 146, 38, PointerButton::Left));
    expect(placed == Point{146, 38} && !highlight && clicks == 1, "rebuilt tree dispatches the drop and suppresses click");
    placed.reset();
    tree.dispatch(mouse(InputType::PointerDown, 20, 20, PointerButton::Left));
    tree.dispatch(mouse(InputType::PointerMove, 150, 80));
    tree.dispatch({.type = InputType::KeyDown, .key = 0x1b});
    expect(!placed && !highlight && !tree.captured(), "Escape clears the drag target without dropping");
}

void overlay_and_column() {
    Tree tree;
    auto root = node("root");
    root.layout = Layout::Overlay;
    auto column = node("column");
    column.layout = Layout::Column;
    auto label = node("label");
    label.on_measure = [](const Widget&, Size) { return Size{90, 18}; };
    column.add(std::move(label));
    auto fill = node("fill");
    fill.weight = 1;
    column.add(std::move(fill));
    root.add(std::move(column));
    root.add(node("front"));
    tree.replace(std::move(root));
    tree.arrange({0, 0, 180, 70});
    expect(tree.find("label")->bounds == Rect{0, 0, 180, 18}, "column uses intrinsic measurement");
    expect(tree.find("fill")->bounds == Rect{0, 18, 180, 52}, "column allocates remaining space using weight");
    expect(tree.find("front")->bounds == Rect{0, 0, 180, 70}, "overlay shares available space between layers");
}

void control_edit_and_measured_scroll() {
    Tree         tree;
    Controls     controls(tree, {}, [](bool) {});
    std::wstring value = L"0.25";
    float        scroll = 200.0F;
    auto         build = [&](float content_height) {
        auto root = node("root");
        auto body = node("properties", {0.0F, 0.0F, 220.0F, 90.0F});
        auto field = node("roughness", {0.0F, content_height - 26.0F, 180.0F, 26.0F});
        controls.bind_text(field, value, [&](std::wstring next) { value = std::move(next); });
        body.add(std::move(field));
        controls.layout_scroll_content(body, scroll, content_height);
        root.add(std::move(body));
        controls.add_scrollbar(root, "properties.scroll", {220.0F, 0.0F, 10.0F, 90.0F}, scroll, content_height);
        tree.replace(std::move(root));
        tree.arrange({0.0F, 0.0F, 240.0F, 140.0F});
    };
    build(250.0F);
    expect(scroll == 160.0F && tree.find("roughness")->bounds.bottom() == 90.0F, "measured scroll shows the final row at its limit");
    expect(tree.focus("roughness"), "property can receive keyboard focus");
    tree.dispatch({.type = InputType::KeyDown, .key = 'A', .control = true});
    tree.dispatch({.type = InputType::Text, .text = L"0.65"});
    expect(value == L"0.25" && controls.text_caret().has_value(), "typing stays in the pending editor until commit");
    controls.flush_edit();
    expect(value == L"0.65" && !tree.focused(), "explicit flush commits before the host command and releases focus");

    build(76.0F);
    expect(scroll == 0.0F && tree.find("roughness")->bounds.bottom() == 76.0F && !tree.find("properties.scroll"),
           "collapsing content clamps scroll and removes its scrollbar");
    expect(tree.focus("roughness"), "same field can start another edit");
    tree.dispatch({.type = InputType::KeyDown, .key = 'A', .control = true});
    tree.dispatch({.type = InputType::CompositionCommit, .text = L"0.75"});
    controls.flush_edit();
    expect(value == L"0.75", "the next edit still commits after reflow and explicit flush");
}

void popup_search_and_tab_overflow() {
    Tree        tree;
    Controls    controls(tree, {}, [](bool) {});
    std::string pending_focus;
    PopupMenu   menu(tree, controls, pending_focus, [] {});
    int         chosen = 0;
    auto        build = [&] {
        auto root = node("root");
        auto invoker = node("invoker", {10.0F, 6.0F, 86.0F, 22.0F});
        bind_button(invoker, [] {});
        root.add(std::move(invoker));
        menu.build(root, {240.0F, 130.0F});
        tree.replace(std::move(root));
        tree.arrange({0.0F, 0.0F, 240.0F, 130.0F});
        if (!pending_focus.empty()) {
            tree.focus(std::exchange(pending_focus, {}));
        }
    };
    build();
    tree.focus("invoker");
    menu.open("menu", {10.0F, 6.0F, 86.0F, 22.0F},
              {{.id = "open", .label = L"Open"},
               {.id = "delete", .label = L"Delete", .enabled = false},
               {.id = "level",
                .label = L"Level",
                .children = {{.id = "duplicate", .label = L"Duplicate Level", .choose = [&] { chosen = 1; }, .keywords = L"clone copy"}}}},
              true);
    build();
    expect(tree.perform("level", Action::Activate), "menu enters a submenu through the semantic tree");
    build();
    expect(tree.perform("menu.search", Action::SetValue, L"CLONE level"), "menu searches title and keywords");
    build();
    expect(tree.focus("menu.search") && menu.input({.type = InputType::KeyDown, .key = 0x0d}), "search Enter activates the visible item");
    build();
    expect(chosen == 1 && !menu.open() && tree.focused() && tree.focused()->id == "invoker", "selection restores the invoker focus");

    auto const thumbnail = [](DrawList&, Rect) {};
    menu.open("menu", {10.F, 6.F, 86.F, 22.F},
              {{.id = "inspect", .label = L"Inspect assigned material"},
               {.id = "stone", .label = L"Stone", .thumbnail = thumbnail},
               {.id = "sand", .label = L"Sand", .thumbnail = thumbnail}},
              true);
    build();
    expect(!tree.find("sand"), "preview rows below the viewport are culled");
    expect(menu.input({.type = InputType::KeyDown, .key = 0x23}), "End navigates to the final preview");
    build();
    auto const* last = tree.focused();
    expect(last && last->id == "sand" && last->bounds.bottom() <= tree.find("menu.items")->bounds.bottom(),
           "keyboard navigation scrolls the entire final preview into view");

    auto const tabs = layout_tab_strip(8, 5, 270.0F, 96.0F, 140.0F, 24.0F);
    expect(tabs.overflow && tabs.visible.begin == 5 && tabs.visible.end == 7 && tabs.width == 123.0F,
           "overflow reserves its control width and keeps the selected tab visible");
}

void hit_test_uses_visible_drop_surface() {
    Tree tree;
    auto root = node("root", {0, 0, 180, 120});
    auto panel = node("panel", {10, 10, 100, 45});
    panel.clip_children = true;
    auto slot = node("slot", {10, 25, 75, 30});
    bind_button(slot, [] {});
    panel.add(std::move(slot));
    root.add(std::move(panel));
    auto overlay = node("overlay", {40, 35, 20, 20});
    overlay.block_input = true;
    root.add(std::move(overlay));
    tree.replace(std::move(root));
    tree.arrange({0, 0, 180, 120});

    auto const* visible = tree.hit_test({25, 42});
    expect(visible && visible->id == "slot", "the visible portion of a drop slot accepts hit testing");
    auto const* covered = tree.hit_test({48, 42});
    expect(covered && covered->id == "overlay", "a drop must not hit a slot underneath a pointer-blocking overlay");
    expect(!tree.hit_test({25, 59}), "a slot clipped by its parent must not accept drops outside the visible region");
}

void dock_tab_drag() {
    Tree                 tree;
    DockTabDrag          drag;
    unsigned             clicks = 0;
    unsigned             redraws = 0;
    std::optional<Dock>  drop;
    std::optional<Point> undocked;
    Rect const           frame{70.F, 0.F, 180.F, 120.F};
    std::array const     zones{DockDropZone{Dock::Left, {0.F, 0.F, 70.F, 24.F}}, DockDropZone{Dock::Right, {250.F, 0.F, 70.F, 24.F}}};
    auto const           build = [&] {
        auto root = node("root");
        auto tab = node("panel.tab", zones.front().tabs);
        bind_button(tab, [&] { ++clicks; });
        drag.bind(
            tab, [&](Point point) { return dock_drop_target(frame, 25.F, zones, point); }, [&] { ++redraws; },
            [&](Dock side, Point) { drop = side; }, [&](Point point) { undocked = point; });
        root.add(std::move(tab));
        tree.replace(std::move(root));
        tree.arrange({0.F, 0.F, 320.F, 120.F});
    };
    build();
    tree.dispatch(mouse(InputType::PointerDown, 10.F, 10.F, PointerButton::Left));
    tree.dispatch(mouse(InputType::PointerUp, 11.F, 11.F, PointerButton::Left));
    expect(clicks == 1 && !drop && redraws == 0, "click activates the dock tab without starting a drag");
    tree.dispatch(mouse(InputType::PointerDown, 10.F, 10.F, PointerButton::Left));
    tree.dispatch(mouse(InputType::PointerMove, 230.F, 62.F));
    expect(drag.preview() == Dock::Right && redraws == 1, "drag previews an eligible viewport edge");
    build();
    tree.dispatch(mouse(InputType::PointerUp, 270.F, 14.F, PointerButton::Left));
    expect(drop == Dock::Right && !drag.preview() && redraws == 2 && clicks == 1,
           "captured drag survives a UI rebuild and drops onto the target tab strip");
    drop.reset();
    tree.dispatch(mouse(InputType::PointerDown, 10.F, 10.F, PointerButton::Left));
    tree.dispatch(mouse(InputType::PointerMove, 230.F, 62.F));
    tree.cancel();
    expect(!drop && !undocked && !drag.preview() && redraws == 4, "cancel clears the dock preview without committing");
    tree.dispatch(mouse(InputType::PointerDown, 10.F, 10.F, PointerButton::Left));
    tree.dispatch(mouse(InputType::PointerMove, 150.F, 62.F));
    tree.dispatch(mouse(InputType::PointerUp, 150.F, 62.F, PointerButton::Left));
    expect(undocked == Point{150.F, 62.F} && !drop && clicks == 1, "dropping away from the dock delivers the floating position");
}

} // namespace

TEST(UiRetainedCore, DrawList) { draw_list(); }

TEST(UiRetainedCore, ReviewSearchesTargetsAndOpensDependencyAcrossBranches) {
    Tree          tree;
    Controls      controls(tree, {}, [](bool) {});
    ReviewBrowser browser;
    auto          options = std::make_shared<std::vector<ReviewOption>>();
    for (unsigned i = 0; i < 100; ++i) {
        options->push_back({std::to_string(i), L"Target " + std::to_wstring(i)});
    }
    auto image = [](std::uint8_t red) {
        return std::make_shared<tajs::core::RgbaImage const>(tajs::core::RgbaImage{1, 1, {red, 17, 51, 255}});
    };
    browser.reset({{.key = "a",
                    .title = L"Source",
                    .shared_options = options,
                    .dependencies = {"b"},
                    .before_image = image(128),
                    .after_image = image(255)},
                   {.key = "b", .parent = "c", .title = L"Dependency"},
                   {.key = "c", .title = L"Branch"}});
    std::string choice;
    auto        build = [&] {
        auto root = node("root", {0, 0, 800, 400});
        browser.build(
            root, "review", root.placement, controls, [](std::string) {},
            [&](std::string key, std::string value) { choice = key + "/" + value; });
        tree.replace(std::move(root));
        tree.arrange({0, 0, 800, 400});
    };
    build();
    DrawList draw;
    tree.draw(draw);
    auto painted = [&](Color color) { return std::ranges::find(draw.commands(), color, &DrawCommand::color) != draw.commands().end(); };
    EXPECT_TRUE(painted(rgb(0x801133)));
    EXPECT_TRUE(painted(rgb(0xff1133)));
    ASSERT_TRUE(tree.perform("review.targets.search", Action::SetValue, L"TARGET 99"));
    build();
    EXPECT_FALSE(tree.find("review.choice.0"));
    ASSERT_TRUE(tree.perform("review.choice.99", Action::Activate));
    EXPECT_EQ(choice, "a/99");
    ASSERT_TRUE(tree.perform("review.row.c", Action::Collapse));
    build();
    ASSERT_TRUE(tree.perform("review.row.a", Action::Activate));
    build();
    ASSERT_FALSE(tree.find("review.row.b"));
    ASSERT_TRUE(tree.perform("review.dependency.0", Action::Activate));
    build();
    ASSERT_TRUE(tree.find("review.row.b"));
    EXPECT_EQ(browser.selected_key(), "b");
}

TEST(UiRetainedCore, ReviewBatchesOnlySharedChoices) {
    Tree          tree;
    Controls      controls(tree, {}, [](bool) {});
    ReviewBrowser browser;
    browser.reset({{.key = "a",
                    .title = L"A",
                    .options = {{"auto", L"Auto (BC7)", L"Auto per texture"}, {"bc7", L"BC7"}},
                    .selected = "auto",
                    .group = L"Compression"},
                   {.key = "other", .title = L"Mapping"},
                   {.key = "b",
                    .title = L"B",
                    .options = {{"none", L"None"}, {"auto", L"Auto (None)", L"Auto per texture"}},
                    .selected = "none",
                    .group = L"Compression"}});
    unsigned calls = 0;
    auto     build = [&] {
        auto root = node("root", {0, 0, 800, 400});
        browser.build(
            root, "review", root.placement, controls, [](std::string) {}, [](std::string, std::string) { ADD_FAILURE(); },
            [&](std::vector<std::string> keys, std::string value) {
                ++calls;
                EXPECT_EQ(keys, (std::vector<std::string>{"b", "a"}));
                EXPECT_EQ(value, "auto");
            });
        tree.replace(std::move(root));
        tree.arrange({0, 0, 800, 400});
    };
    build();
    EXPECT_FALSE(tree.find("review.check.other"));
    ASSERT_TRUE(tree.perform("review.check.b", Action::Toggle));
    build();
    ASSERT_TRUE(tree.find("review.choice.none"));
    ASSERT_TRUE(tree.perform("review.check.a", Action::Toggle));
    build();
    EXPECT_FALSE(tree.find("review.choice.bc7"));
    EXPECT_FALSE(tree.find("review.choice.none"));
    ASSERT_TRUE(tree.find("review.choice.auto"));
    EXPECT_EQ(tree.find("review.choice.auto")->label, L"Auto per texture");
    ASSERT_TRUE(tree.perform("review.choice.auto", Action::Activate));
    EXPECT_EQ(calls, 1U);
    ASSERT_TRUE(tree.perform("review.row.a", Action::Activate));
    build();
    EXPECT_TRUE(tree.find("review.choice.bc7"));
}

TEST(UiRetainedCore, ReviewUsesParentIdentityAndFindsHiddenDiagnostics) {
    Tree          tree;
    Controls      controls(tree, {}, [](bool) {});
    ReviewBrowser browser;
    browser.reset({{.key = "child", .parent = "second", .title = L"Child", .detail = L"Missing chart", .blocking = true},
                   {.key = "first", .title = L"Group"},
                   {.key = "second", .title = L"Group"}});
    auto rebuild = [&] {
        auto root = node("root", {0, 0, 800, 400});
        browser.build(root, "review", root.placement, controls, [](std::string) {}, [](std::string, std::string) {});
        tree.replace(std::move(root));
        tree.arrange({0, 0, 800, 400});
    };
    rebuild();
    ASSERT_TRUE(tree.find("review.title"));
    EXPECT_EQ(tree.find("review.title")->label, L"Child");
    ASSERT_TRUE(tree.perform("review.row.second", Action::Collapse));
    rebuild();
    EXPECT_FALSE(tree.find("review.row.child"));
    ASSERT_TRUE(tree.perform("review.search", Action::SetValue, L"CHART"));
    rebuild();
    ASSERT_TRUE(tree.find("review.row.child"));
    EXPECT_FALSE(tree.find("review.row.first"));
    float const x = tree.find("review.title")->bounds.x;
    ASSERT_TRUE(tree.perform("review.split", Action::Increment));
    rebuild();
    EXPECT_GT(tree.find("review.title")->bounds.x, x);
    std::vector<ReviewEntry> many;
    for (unsigned i = 0; i < 80; ++i) {
        many.push_back({.key = std::to_string(i), .title = L"Member " + std::to_wstring(i)});
    }
    browser.reset(std::move(many));
    rebuild();
    ASSERT_FALSE(tree.find("review.row.79"));
    ASSERT_TRUE(tree.perform("review.row.79", Action::Activate));
    rebuild();
    ASSERT_TRUE(tree.find("review.row.79"));
    EXPECT_EQ(tree.find("review.title")->label, L"Member 79");
}

TEST(UiRetainedCore, DrawListRejectsInvalidGeometry) { draw_list_rejects_invalid_geometry(); }

TEST(UiRetainedCore, TextEditing) { text_editing(); }

TEST(UiRetainedCore, TextLayoutRejectsInvalidScale) { text_layout_rejects_invalid_scale(); }

TEST(UiRetainedCore, LayoutAndScroll) { layout_and_scroll(); }

TEST(UiRetainedCore, PointerAndSemantics) { pointer_and_semantics(); }

TEST(UiRetainedCore, SplitterAndGrid) { splitter_and_grid(); }

TEST(UiRetainedCore, TextOverflowAndDrag) { text_overflow_and_drag(); }

TEST(UiRetainedCore, OverlayAndColumn) { overlay_and_column(); }

TEST(UiRetainedCore, ControlEditAndMeasuredScroll) { control_edit_and_measured_scroll(); }

TEST(UiRetainedCore, PopupSearchAndTabOverflow) { popup_search_and_tab_overflow(); }

TEST(UiRetainedCore, HitTestUsesVisibleDropSurface) { hit_test_uses_visible_drop_surface(); }

TEST(UiRetainedCore, DockTabDrag) { dock_tab_drag(); }

TEST(UiRetainedCore, ClickCaptureRespectsClippingAndReleaseButton) {
    Tree   tree;
    Widget root = node("root");
    auto&  clip = root.add(node("clip", {0, 0, 50, 50}));
    clip.clip_children = true;
    auto& button = clip.add(node("button", {0, 0, 100, 40}));
    int   single = 0, twice = 0;
    bind_clickable(button, [&](InputEvent const&) { ++single; }, {}, [&](InputEvent const&) { ++twice; });
    auto& decoration = root.add(node("decoration", {0, 0, 35, 40}));
    decoration.pointer_passthrough = true;
    decoration.on_input = [](Widget&, InputEvent const&) { return InputReply::Handled; };
    tree.replace(std::move(root));
    tree.arrange({0, 0, 120, 80});
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerDown, 20, 20, PointerButton::Left)));
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerUp, 20, 20, PointerButton::Right)));
    ASSERT_TRUE(tree.captured());
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerUp, 75, 20, PointerButton::Left)));
    EXPECT_EQ(single, 0);
    EXPECT_TRUE(tree.dispatch({.type = InputType::PointerDown, .position = {20, 20}, .button = PointerButton::Left, .clicks = 2}));
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerUp, 20, 20, PointerButton::Left)));
    EXPECT_EQ(twice, 1);
    EXPECT_TRUE(tree.dispatch({.type = InputType::KeyDown, .key = 32, .repeat = true}));
    EXPECT_EQ(single, 0);
    EXPECT_FALSE(tree.dispatch({.type = InputType::FocusLost}));
    EXPECT_EQ(tree.focused(), nullptr);
    tree.dispatch({.type = InputType::FocusGained});
    ASSERT_TRUE(tree.focused());
    EXPECT_EQ(tree.focused()->id, "button");
}

TEST(UiRetainedCore, NestedHorizontalScrollPassesRemainderToItsAncestor) {
    Tree     tree;
    Controls controls(tree, {}, [](bool) {});
    float    outer_offset = 0, inner_offset = 0;
    Widget   root = node("root");
    auto&    outer = root.add(node("outer", {0, 0, 160, 80}));
    controls.bind_scroll_region(outer, outer_offset, 300, Axis::Horizontal);
    auto& inner = outer.add(node("inner", {10, 0, 100, 80}));
    controls.bind_scroll_region(inner, inner_offset, 130, Axis::Horizontal);
    tree.replace(std::move(root));
    tree.arrange({0, 0, 200, 80});
    EXPECT_TRUE(tree.dispatch({.type = InputType::Wheel, .position = {20, 30}, .wheel_horizontal = 1}));
    EXPECT_FLOAT_EQ(inner_offset, 30);
    EXPECT_FLOAT_EQ(outer_offset, 12);
    EXPECT_TRUE(tree.perform("outer", Action::SetScrollPercent, L"50 -1"));
    EXPECT_FLOAT_EQ(outer_offset, 70);
}

TEST(UiRetainedCore, StableSelectionKeepsTheRangeAnchorAcrossOrderingChanges) {
    Selection<int>   selection;
    std::array const order{1, 2, 3, 4};
    selection.change(2, order, SelectionChange::Replace);
    selection.change(4, order, SelectionChange::Extend);
    std::array const filtered{4, 2, 1};
    selection.change(1, filtered, SelectionChange::Extend);
    std::array const expected{2, 1};
    EXPECT_TRUE(std::ranges::equal(selection.items(), expected));
    selection.reconcile([](int id) { return id != 2; });
    EXPECT_EQ(selection.current(), 1);
    ASSERT_EQ(selection.items().size(), 1U);
    EXPECT_EQ(selection.items().front(), 1);
}

TEST(UiRetainedCore, VirtualCollectionPublishesChildrenInModelOrder) {
    CollectionView model;
    float          offset = 0;
    model.update({{"row.0", L"First", {}}, {"row.1", L"Second", {}}, {"row.2", L"Third", {}}}, 1, 25, 25, offset);
    auto  root = node("root");
    auto& rows = root.add(node("rows", {0, 0, 100, 25}));
    rows.add(node("row.1", {0, 0, 100, 25}));
    bind_virtual_items(
        rows, model, {.begin = 1, .end = 2},
        [&](std::size_t index) {
            return SemanticNode{.id = model.items()[index].id,
                                .parent_id = "rows",
                                .role = Role::ListItem,
                                .label = model.items()[index].label,
                                .value = {},
                                .bounds = {},
                                .enabled = true,
                                .focused = false,
                                .actions = {},
                                .capabilities = {}};
        },
        [](std::size_t, Action) { return false; });
    Tree tree;
    tree.replace(std::move(root));
    tree.arrange({0, 0, 100, 25});
    auto const semantic = tree.semantics();
    ASSERT_EQ(semantic.size(), 5U);
    EXPECT_EQ(semantic[2].id, "row.0");
    EXPECT_TRUE(semantic[2].bounds.empty());
    EXPECT_EQ(semantic[3].id, "row.1");
    EXPECT_FALSE(semantic[3].bounds.empty());
    EXPECT_EQ(semantic[4].id, "row.2");
    EXPECT_TRUE(semantic[4].bounds.empty());
    model.update({}, 1, 25, 25, offset);
    EXPECT_EQ(tree.semantics().size(), 3U);
}

TEST(UiRetainedCore, TableLayoutRejectsUnavailableColumns) {
    auto             table = node("table");
    auto             header = node("header");
    std::array const columns{TableColumn{.id = "empty", .title = L"Empty", .weight = 0}};
    auto const       layout =
        bind_table(table, header, columns, 1, 150, [](TableColumn const& column, Rect bounds) { return node(column.id, bounds); });
    EXPECT_TRUE(layout.cell(0, 0, 25).empty());
    EXPECT_TRUE(layout.cell(std::numeric_limits<std::size_t>::max(), 0, 25).empty());
}

TEST(UiRetainedCore, ResizeAtBoundDoesNotCommit) {
    float         size = 10;
    unsigned      commits = 0;
    ResizeGesture resize;
    Tree          tree;
    auto          root = node("root");
    auto&         grip = root.add(node("resize", {0, 0, 25, 25}));
    bind_resize(
        grip, resize, {.axis = Axis::Horizontal, .minimum = 10, .maximum = 20, .step = 5}, [&] { return size; },
        [&](float value) { size = value; }, [&] { ++commits; });
    tree.replace(std::move(root));
    tree.arrange({0, 0, 100, 25});
    ASSERT_TRUE(tree.focus("resize"));
    EXPECT_TRUE(tree.dispatch({.type = InputType::KeyDown, .key = 0x25}));
    EXPECT_EQ(commits, 0U);
    EXPECT_TRUE(tree.dispatch({.type = InputType::KeyDown, .key = 0x27}));
    EXPECT_FLOAT_EQ(size, 15);
    EXPECT_EQ(commits, 1U);
    EXPECT_TRUE(tree.perform("resize", Action::SetValue, L"15"));
    EXPECT_EQ(commits, 1U);
}

TEST(UiRetainedCore, NumericScrubFineAdjustmentSurvivesRebuildAndCancels) {
    Tree                        tree;
    Controls                    controls(tree, {}, [](bool) {}, {.read = [] { return L"-0.000123"; }, .write = {}});
    std::optional<std::wstring> preview;
    std::vector<std::wstring>   commits;
    auto const                  build = [&](std::wstring const& value) {
        auto  root = node("root");
        auto& field = root.add(node("number", {0, 0, 100, 25}));
        controls.bind_numeric(
            field, value, {.step = .5}, [&](std::wstring edit) { commits.push_back(std::move(edit)); },
            [&](std::optional<std::wstring> edit) { preview = std::move(edit); });
        tree.replace(std::move(root));
        tree.arrange({0, 0, 100, 100});
    };

    build(L"-20");
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerDown, 10, 10, PointerButton::Left)));
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerMove, 30, 10)));
    EXPECT_EQ(preview, L"-10");
    build(L"-20");
    EXPECT_TRUE(tree.dispatch({.type = InputType::PointerMove, .position = {30, 10}, .shift = true}));
    EXPECT_EQ(preview, L"-10");
    EXPECT_TRUE(tree.dispatch({.type = InputType::PointerMove, .position = {50, 10}, .shift = true}));
    EXPECT_EQ(preview, L"-9");
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerUp, 50, 10, PointerButton::Left)));
    EXPECT_FALSE(preview);
    EXPECT_EQ(commits, std::vector<std::wstring>{L"-9"});

    build(L"-9");
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerDown, 20, 10, PointerButton::Left)));
    EXPECT_TRUE(tree.dispatch(mouse(InputType::PointerMove, 40, 10)));
    EXPECT_EQ(preview, L"1");
    EXPECT_TRUE(tree.dispatch({.type = InputType::PointerCancel}));
    EXPECT_FALSE(preview);
    EXPECT_EQ(commits, std::vector<std::wstring>{L"-9"});

    ASSERT_TRUE(tree.perform("number", Action::Focus));
    ASSERT_TRUE(tree.dispatch({.type = InputType::KeyDown, .key = 'A', .control = true}));
    ASSERT_TRUE(tree.dispatch({.type = InputType::KeyDown, .key = 'V', .control = true}));
    ASSERT_TRUE(tree.dispatch({.type = InputType::KeyDown, .key = 13}));
    EXPECT_EQ(commits, (std::vector<std::wstring>{L"-9", L"-0.000123"}));
}

TEST(UiRetainedCore, InspectorAndComparisonPreserveSemanticValuesAtNarrowWidths) {
    Tree             tree;
    auto             root = node("root");
    std::array const fields{InspectionField{"path", L"Location", L"Materials/Exterior/Window"}};
    auto const       style = default_ui_style();
    property_inspector(root, "details", {0, 0, 180, property_inspector_height(*style, fields.size())}, *style, fields);
    comparison_row(root, "quality", {0, property_inspector_height(*style, fields.size()), 180, 30}, *style, L"Quality", L"Draft", L"Final");
    tree.replace(std::move(root));
    tree.arrange({0, 0, 180, 56});
    ASSERT_NE(tree.find("details.path"), nullptr);
    EXPECT_EQ(tree.find("details.path")->value, L"Materials/Exterior/Window");
    auto const* before = tree.find("quality.before");
    auto const* after = tree.find("quality.after");
    ASSERT_TRUE(before && after);
    EXPECT_EQ(before->value, L"Draft");
    EXPECT_EQ(after->value, L"Final");
    EXPECT_LE(before->bounds.right(), after->bounds.x);
    EXPECT_LE(after->bounds.right(), 180.F);
}

TEST(UiRetainedCore, TaskProgressCancelsOnceAndExposesOnlyKnownRange) {
    Tree       tree;
    unsigned   requests = 0;
    auto const style = default_ui_style();
    auto       build = [&](std::optional<float> fraction) {
        auto root = node("root");
        task_progress(root, "work", {0, 0, 300, 34}, *style, L"Preparing", fraction, [&] { ++requests; }, requests != 0);
        tree.replace(std::move(root));
        tree.arrange({0, 0, 300, 34});
    };
    build(.42F);
    ASSERT_TRUE(tree.find("work")->semantics.range);
    EXPECT_NEAR(tree.find("work")->semantics.range->value, .42, .001);
    EXPECT_TRUE(tree.find("work")->semantics.range->read_only);
    EXPECT_TRUE(tree.perform("work.cancel", Action::Activate));
    build(std::nullopt);
    EXPECT_FALSE(tree.find("work")->semantics.range);
    EXPECT_FALSE(tree.perform("work.cancel", Action::Activate));
    EXPECT_EQ(requests, 1U);
}

TEST(UiRetainedCore, LiveStyleAndDensityChangePreservesActiveEditAndAgreement) {
    Tree         tree;
    auto         style = make_shared_ui_style();
    Controls     controls(tree, style, [](bool) {});
    std::wstring committed = L"WWWWWWWWWWWWWWWW";
    int          commits = 0, previews = 0, cancels = 0;
    auto const   build = [&](std::shared_ptr<UiStyle const> const& active_style) {
        auto root = node("root");
        root.style = active_style;
        auto& field = root.add(node("edit.name", {0, 0, 96, active_style->control_height()}));
        field.target_id = "entity.1";
        Controls::EditPolicy policy{};
        policy.preview = [&](std::wstring_view) { ++previews; };
        policy.cancel = [&] { ++cancels; };
        controls.bind_text(
            field, committed,
            [&](std::wstring next) {
                ++commits;
                committed = std::move(next);
            },
            std::move(policy), active_style);
        tree.replace(std::move(root));
        tree.arrange({0, 0, 200, 80});
    };

    build(style);
    ASSERT_TRUE(tree.focus("edit.name"));
    tree.dispatch({.type = InputType::Text, .text = L"XYZ"});
    // Start an active IME composition and non-empty selection before switching style and density.
    tree.dispatch({.type = InputType::CompositionUpdate, .text = L"\u65e5\u672c", .composition_caret = 1});
    EXPECT_EQ(commits, 0);
    EXPECT_EQ(cancels, 0);
    int const previews_before_switch = previews;

    TypographyProfile bigger{};
    bigger.text_scale = 1.25F;
    bigger.density = Density::Comfortable;
    bigger.role_override(TextRole::Control) = RoleOverride{.weight = 600U};
    auto const style_b = make_shared_ui_style({}, bigger, 1.F);
    controls.set_style(style_b);
    build(style_b);

    EXPECT_EQ(commits, 0);
    EXPECT_EQ(previews, previews_before_switch);
    EXPECT_EQ(cancels, 0);
    ASSERT_TRUE(controls.editing("edit.name"));
    auto const caret_after = controls.text_caret();
    ASSERT_TRUE(caret_after.has_value());
    auto const* widget = tree.find("edit.name");
    ASSERT_NE(widget, nullptr);
    EXPECT_GE(caret_after->x, widget->bounds.x);
    EXPECT_LE(caret_after->x, widget->bounds.right());
    // Commit IME and undo to prove undo history survived the style change.
    tree.dispatch({.type = InputType::CompositionCommit, .text = L"!"});
    tree.dispatch({.type = InputType::KeyDown, .key = 'Z', .control = true});
    controls.flush_edit();
    EXPECT_EQ(commits, 1);
    EXPECT_EQ(committed, L"WWWWWWWWWWWWWWWWXYZ");
}

TEST(UiRetainedCore, RecycledRowTargetIdCancelsEditOnce) {
    Tree       tree;
    auto       style = default_ui_style();
    Controls   controls(tree, style, [](bool) {});
    int        commits = 0, cancels = 0;
    auto const build = [&](std::string target, std::wstring value) {
        auto  root = node("root");
        auto& row = root.add(node("row.0", {0, 0, 140, 28}));
        row.target_id = std::move(target);
        Controls::EditPolicy policy{};
        policy.cancel = [&] { ++cancels; };
        controls.bind_text(row, std::move(value), [&](std::wstring) { ++commits; }, std::move(policy));
        tree.replace(std::move(root));
        tree.arrange({0, 0, 200, 60});
    };
    build("entity.1", L"First");
    ASSERT_TRUE(tree.focus("row.0"));
    tree.dispatch({.type = InputType::Text, .text = L" edited"});
    ASSERT_TRUE(controls.editing("row.0"));
    // Recycle the same widget ID for a different logical entity: edit must cancel once without committing.
    build("entity.2", L"Second");
    EXPECT_FALSE(controls.editing("row.0"));
    EXPECT_EQ(commits, 0);
    EXPECT_EQ(cancels, 1);
}

TEST(UiRetainedCore, ReplacedFontCatalogLivesUntilLastStyleIsReleased) {
    // Start outside any generation retained by earlier layout or default style caches.
    refresh_font_catalog();
    std::weak_ptr<DWriteCatalogSnapshot const> const original = current_dwrite_catalog();
    TypographyProfile const                          profile{.interface_families = {L"TajsUI absent test family"}};
    auto                                             style = resolve_text_style(TextRole::Body, profile);
    ASSERT_TRUE(style->used_fallback_family);

    refresh_font_catalog();
    auto const replacement = resolve_text_style(TextRole::Body, profile);
    EXPECT_NE(replacement->catalog_generation, style->catalog_generation);
    EXPECT_EQ(style_dwrite_catalog(*replacement), current_dwrite_catalog().get());
    ASSERT_FALSE(original.expired());
    EXPECT_EQ(style_dwrite_catalog(*style), original.lock().get());

    // Shape after replacement. Thread exit releases the layout cache's independent catalog claim.
    std::thread worker([&] {
        Size measured{};
        EXPECT_NO_THROW(measured = measure_text(L"Retained style", 300.F, style));
        EXPECT_GT(measured.width, 0.F);
    });
    worker.join();
    style.reset();
    EXPECT_TRUE(original.expired());
}

TEST(UiRetainedCore, StyleInterningSharesLiveStylesAndReleasesTransientOnes) {
    refresh_font_catalog();
    // Same effective size and hash, different host and system scales.
    TypographyProfile const scaled{.text_scale = 1.25F};
    auto const              host = resolve_text_style(TextRole::Body, scaled, nullptr, nullptr, 1.F);
    auto                    system_scaled = resolve_text_style(TextRole::Body, {}, nullptr, nullptr, 1.25F);
    EXPECT_EQ(host->effective_em_dip, system_scaled->effective_em_dip);
    EXPECT_NE(host, system_scaled);

    for (unsigned i = 0; i < 256; ++i) {
        RoleOverride const                           size{.em_dip = 24.F + static_cast<float>(i)};
        std::weak_ptr<ResolvedTextStyle const> const transient = resolve_text_style(TextRole::Body, {}, nullptr, &size, 1.F);
        ASSERT_TRUE(transient.expired()) << i;
    }
    EXPECT_EQ(host, resolve_text_style(TextRole::Body, scaled, nullptr, nullptr, 1.F));
    EXPECT_EQ(system_scaled, resolve_text_style(TextRole::Body, {}, nullptr, nullptr, 1.25F));

    // Replacing an expired entry must leave the other style with the same hash intact.
    system_scaled.reset();
    system_scaled = resolve_text_style(TextRole::Body, {}, nullptr, nullptr, 1.25F);
    ASSERT_TRUE(system_scaled);
    EXPECT_EQ(system_scaled->system_text_scale, 1.25F);
    EXPECT_EQ(host, resolve_text_style(TextRole::Body, scaled, nullptr, nullptr, 1.F));
}

TEST(UiRetainedCore, SyntheticCatalogResolverHandlesMissingAxesAliasesAndFallbacks) {
    SyntheticCatalogSpec catalog;
    catalog.generation = 7;
    catalog.axis_api_available = true;
    FontFamilyCapability variable;
    variable.canonical_name = L"VarSans";
    variable.localized_name = L"VarSans";
    variable.aliases = {L"VarSans Alias"};
    variable.has_variations = true;
    variable.union_axes = {{axis_tag_wght, 100.F, 900.F, 400.F}, {axis_tag_wdth, 75.F, 125.F, 100.F}, {axis_tag_opsz, 8.F, 36.F, 14.F}};
    variable.faces = {{400U, 5U, false, variable.union_axes}};

    FontFamilyCapability static_segoe;
    static_segoe.canonical_name = L"Segoe UI";
    static_segoe.localized_name = L"Segoe UI";
    static_segoe.has_variations = false;
    static_segoe.faces = {{400U, 5U, false, {}}, {600U, 5U, false, {}}, {700U, 5U, false, {}}};
    catalog.families = {variable, static_segoe};

    // 1. Alias match + axis clamping + fixed opsz.
    TypographyProfile var_profile;
    var_profile.interface_families = {L"VarSans Alias"};
    var_profile.width_axis = 60.F; // below 75 -> clamped
    var_profile.optical = OpticalMode::Fixed;
    var_profile.fixed_optical_points = 48.F; // above 36 -> clamped
    var_profile.role_override(TextRole::Control) = RoleOverride{.weight = 375U};
    auto const resolved_var = resolve_text_style_synthetic(catalog, TextRole::Control, var_profile);
    EXPECT_EQ(resolved_var->effective_family, L"VarSans");
    EXPECT_FALSE(resolved_var->used_fallback_family);
    EXPECT_EQ(resolved_var->effective_weight, 375U);
    ASSERT_TRUE(resolved_var->fixed_optical_points.has_value());
    EXPECT_FLOAT_EQ(*resolved_var->fixed_optical_points, 36.F);
    EXPECT_TRUE(std::ranges::any_of(resolved_var->effective_axes, [](AxisValue a) { return a.tag == axis_tag_wdth && a.value == 75.F; }));
    EXPECT_TRUE(std::ranges::any_of(
        resolved_var->adjustments, [](AxisAdjustment adj) { return adj.tag == axis_tag_wdth && adj.kind == AxisAdjustmentKind::Clamped; }));

    // 2. Missing requested family falls back to Segoe UI and never carries SF/custom axes into fallback.
    TypographyProfile missing_profile;
    missing_profile.interface_families = {L"Missing Trial Family"};
    missing_profile.width_axis = 95.F;
    missing_profile.role_override(TextRole::Control) = RoleOverride{.weight = 375U};
    auto const resolved_missing = resolve_text_style_synthetic(catalog, TextRole::Control, missing_profile);
    EXPECT_EQ(resolved_missing->effective_family, L"Segoe UI");
    EXPECT_TRUE(resolved_missing->used_fallback_family);
    EXPECT_EQ(resolved_missing->effective_weight, 400U);
    EXPECT_TRUE(resolved_missing->weight_approximated);
    EXPECT_TRUE(resolved_missing->effective_axes.empty());
    EXPECT_TRUE(std::ranges::any_of(resolved_missing->adjustments, [](AxisAdjustment adj) {
        return adj.tag == axis_tag_wdth && adj.kind == AxisAdjustmentKind::InactiveUnsupported;
    }));

    // 3. Degraded API (no IDWriteFactory6) still resolves static closest weight safely.
    catalog.axis_api_available = false;
    auto const degraded = resolve_text_style_synthetic(catalog, TextRole::Control, var_profile);
    EXPECT_EQ(degraded->effective_family, L"VarSans");
    EXPECT_FALSE(degraded->variable_capable);
    EXPECT_TRUE(degraded->effective_axes.empty());

    // 4. Reject overflowing em product / NaN scale before map lookup.
    TypographyProfile bad_scale;
    bad_scale.text_scale = std::numeric_limits<float>::quiet_NaN();
    EXPECT_THROW(static_cast<void>(resolve_text_style_synthetic(catalog, TextRole::Control, bad_scale)), std::invalid_argument);
    TypographyProfile huge_scale;
    huge_scale.text_scale = std::numeric_limits<float>::max();
    EXPECT_THROW(static_cast<void>(resolve_text_style_synthetic(catalog, TextRole::Control, huge_scale)), std::invalid_argument);
}

TEST(UiRetainedCore, TextCacheHitsAndMissesFollowStyleAndBoundsDeltas) {
    auto const         style_standard = make_shared_ui_style({}, {.density = Density::Standard}, 1.F);
    auto const         style_compact = make_shared_ui_style({}, {.density = Density::Compact}, 1.F);
    std::wstring const probe = L"Cache delta probe 12345";

    // Prime layout cache once.
    static_cast<void>(text_layout(probe, {240.F, 28.F}, style_standard->role(TextRole::Control), TextOverflow::Ellipsis));
    auto const after_prime = text_layout_stats();

    // Density-only change at identical box bounds must hit the exact same natural layout (0 new misses).
    static_cast<void>(text_layout(probe, {240.F, 28.F}, style_compact->role(TextRole::Control), TextOverflow::Ellipsis));
    auto const after_density = text_layout_stats();
    EXPECT_EQ(after_density.misses, after_prime.misses);
    EXPECT_GT(after_density.hits, after_prime.hits);

    // Pure color change on DrawList::text does not touch layout creation at all.
    DrawList list;
    list.text({0, 0, 240, 28}, probe, style_standard->role(TextRole::Control), rgb(0xff0000), TextOverflow::Ellipsis);
    list.text({0, 0, 240, 28}, probe, style_standard->role(TextRole::Control), rgb(0x00ff00), TextOverflow::Ellipsis);
    EXPECT_EQ(text_layout_stats().misses, after_density.misses);

    // Scale change produces a new resolved style and misses layout/format cache.
    auto const style_scaled = make_shared_ui_style({}, {.text_scale = 1.15F}, 1.F);
    static_cast<void>(text_layout(probe, {240.F, 28.F}, style_scaled->role(TextRole::Control), TextOverflow::Ellipsis));
    EXPECT_GT(text_layout_stats().misses, after_density.misses);
}

TEST(UiRetainedCore, WrappedLayoutAndVirtualHighWaterMatchIndependentDirectWriteOracle) {
    auto const         style = make_shared_ui_style({}, {.text_scale = 1.25F}, 1.F);
    auto const         role_style = style->role(TextRole::Control);
    std::wstring const sample = L"Wrapped inspector warning that spans multiple lines at narrow width.";
    float const        narrow_w = 135.F;
    auto const         measured = measure_text_metrics(sample, narrow_w, {.style = role_style, .overflow = TextOverflow::Wrap});

    // Independent DirectWrite oracle constructed directly from IDWriteFactory.
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
    ASSERT_TRUE(SUCCEEDED(text_factory().CreateTextFormat(
        role_style->effective_family.c_str(), nullptr, static_cast<DWRITE_FONT_WEIGHT>(role_style->effective_weight),
        DWRITE_FONT_STYLE_NORMAL, static_cast<DWRITE_FONT_STRETCH>(role_style->effective_stretch), role_style->effective_em_dip, L"",
        format.GetAddressOf())));
    ASSERT_TRUE(SUCCEEDED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP)));
    Microsoft::WRL::ComPtr<IDWriteTextLayout> oracle;
    ASSERT_TRUE(SUCCEEDED(text_factory().CreateTextLayout(sample.c_str(), static_cast<UINT32>(sample.size()), format.Get(), narrow_w,
                                                          65536.F, oracle.GetAddressOf())));
    DWRITE_TEXT_METRICS oracle_metrics{};
    ASSERT_TRUE(SUCCEEDED(oracle->GetMetrics(&oracle_metrics)));
    EXPECT_EQ(measured.line_count, oracle_metrics.lineCount);
    EXPECT_NEAR(measured.height, oracle_metrics.height, 0.5F);
    EXPECT_GT(measured.line_count, 2U);

    // CollectionView high-water pitch raises and retains pitch when realized rows contain tall fallback scripts.
    CollectionView              view;
    float                       offset = 0.F;
    std::vector<CollectionItem> items;
    for (int i = 0; i < 30; ++i) {
        items.push_back({std::format("r.{}", i), i == 2 ? L"\u65e5\u672c\u8a9e \U0001F680" : L"Item", {}});
    }
    view.update(std::move(items), 1U, 14.F, 120.F, offset);
    auto const range = view.visible_fitting(offset, role_style, 6.F);
    EXPECT_GT(range.end, range.begin);
    EXPECT_GE(view.pitch(),
              std::ceil(measure_text(L"\u65e5\u672c\u8a9e \U0001F680", 65536.F, role_style, TextOverflow::Clip).height + 6.F));
}

TEST(UiRetainedCore, InstalledVariableFontIntegrationWhenAvailable) {
    auto const families = installed_font_families();
    auto const it = std::ranges::find_if(families, [](FontFamilyCapability const& family) {
        auto const* wght = family.find_axis(axis_tag_wght);
        return family.has_variations && wght && wght->variable();
    });
    if (it == families.end()) {
        GTEST_SKIP() << "No installed DirectWrite variable font with a variable wght axis was found on this host.";
    }
    TypographyProfile light_profile{};
    light_profile.interface_families = {it->canonical_name};
    light_profile.role_override(TextRole::Body) = RoleOverride{.weight = 350U};
    TypographyProfile bold_profile{};
    bold_profile.interface_families = {it->canonical_name};
    bold_profile.role_override(TextRole::Body) = RoleOverride{.weight = 700U};
    auto const light = resolve_text_style(TextRole::Body, light_profile);
    auto const bold = resolve_text_style(TextRole::Body, bold_profile);
    EXPECT_FALSE(light->used_fallback_family);
    EXPECT_TRUE(light->variable_capable);
    auto const light_runs = inspect_text_runs(L"Hamburgefonstiv", {1000.F, 100.F}, {.style = light});
    auto const bold_runs = inspect_text_runs(L"Hamburgefonstiv", {1000.F, 100.F}, {.style = bold});
    ASSERT_FALSE(light_runs.empty());
    ASSERT_FALSE(bold_runs.empty());
    auto const find_wght = [](ShapedRunInfo const& run) -> std::optional<float> {
        for (auto const& axis : run.actual_axes) {
            if (axis.tag == axis_tag_wght) {
                return axis.value;
            }
        }
        return std::nullopt;
    };
    auto const w_light = find_wght(light_runs.front());
    auto const w_bold = find_wght(bold_runs.front());
    ASSERT_TRUE(w_light.has_value());
    ASSERT_TRUE(w_bold.has_value());
    EXPECT_LT(*w_light, *w_bold);
}
