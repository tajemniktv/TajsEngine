#include "editor/workspace_internal.h"
#include "editor/window_chrome.h"
#include "engine/ui/controls/interactions.h"
#include "editor/editor_shortcuts.h"

#include "editor/scene_tools.h"
#include "engine/assets/derived_data.h"
#include "engine/core/units.h"
#include "engine/platform/clipboard.h"
#include "engine/scene/authoring.h"
#include "engine/scene/components.h"
#include "editor/view_catalog.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>
#include <memory>
#include <numeric>
#include <utility>

namespace tajs::editor {
using namespace ui;

namespace {
constexpr std::array pane_names{L"Outliner", L"Details", L"Content", L"Output Log", L"Diagnostics"};
constexpr auto       viewport_overlay = ui::rgb(0x181829, .88F);
constexpr float      full_toolbar_width = 1160.0F;
constexpr float      save_toolbar_width = 650.0F;
constexpr float      compact_title_width = 980.0F;

std::wstring percentage(int value) { return value < 0 ? L"\u2014" : std::format(L"{}%", value); }

WorkspacePreferences& show_dock(WorkspacePreferences& layout, DockPanel panel, std::optional<DockSide> side = {}) {
    auto* dock = [&]() -> DockSide* {
        switch (panel) {
            case DockPanel::Outliner:
                layout.outliner_visible = true;
                return &layout.outliner_dock;
            case DockPanel::Details:
                layout.details_visible = true;
                return &layout.details_dock;
            case DockPanel::Content:
                layout.assets_visible = true;
                return &layout.content_dock;
            case DockPanel::OutputLog:
            case DockPanel::Diagnostics:
                return nullptr;
        }
        return nullptr;
    }();
    if (dock == nullptr) {
        return layout;
    }
    *dock = side.value_or(*dock);
    switch (*dock) {
        case DockSide::Left:
            layout.left_dock_tab = panel;
            break;
        case DockSide::Right:
            layout.right_dock_tab = panel;
            break;
        case DockSide::Bottom:
            layout.output_log_visible = false;
            break;
    }
    return layout;
}

std::string action_id(Action action) { return std::format("command.{}", static_cast<unsigned>(action)); }

DockSide dock_side(ui::Dock side) {
    return side == ui::Dock::Left ? DockSide::Left : side == ui::Dock::Right ? DockSide::Right : DockSide::Bottom;
}

void assign_panel(WorkspacePreferences& layout, bool& diagnostics, DockPanel panel, std::optional<DockSide> side) {
    if (panel >= DockPanel::OutputLog) {
        layout.output_log_visible = panel == DockPanel::OutputLog;
        diagnostics = panel == DockPanel::Diagnostics;
        if (layout.content_dock == DockSide::Bottom) {
            layout.assets_visible = false;
        }
    } else {
        show_dock(layout, panel, side);
        if (panel == DockPanel::Content && layout.content_dock == DockSide::Bottom) {
            diagnostics = false;
        }
    }
}

WorkspaceLayout visible_layout(RECT client, WorkspacePreferences layout, bool focus, bool diagnostics, std::bitset<5> floating) {
    layout.outliner_visible &= !floating.test(static_cast<unsigned>(DockPanel::Outliner));
    layout.details_visible &= !floating.test(static_cast<unsigned>(DockPanel::Details));
    layout.assets_visible &= !floating.test(static_cast<unsigned>(DockPanel::Content));
    layout.output_log_visible &= !floating.test(static_cast<unsigned>(DockPanel::OutputLog));
    return workspace_layout(client, layout, focus, diagnostics && !floating.test(static_cast<unsigned>(DockPanel::Diagnostics)));
}
} // namespace

std::wstring Workspace::State::number(float value) { return std::format(L"{:.6g}", value); }

bool Workspace::State::matches(std::wstring_view value, std::wstring_view query) {
    return query.empty() ||
           !std::ranges::search(value, query, [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }).empty();
}

std::string Workspace::State::key(std::string_view group, std::size_t id) { return std::format("{}.{}", group, id); }

Workspace::State::Item Workspace::State::node(std::string id, Role role, Box b, std::wstring label) {
    return ui::control_widget(std::move(id), role, b, std::move(label));
}

void Workspace::State::surface(DrawList& out, Box b, Color color, bool const outline) {
    auto stroke = outline ? border : Color{.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F};
    stroke.a *= color.a;
    out.rectangle(b, color, std::min(editor_theme.panel_radius, std::min(b.width, b.height) * .28F), stroke);
}

void Workspace::State::caption(DrawList& out, Box b, std::wstring_view const value, Color color, bool const heading,
                               TextOverflow overflow) {
    if (b.width > 0.0F && b.height > 0.0F && !value.empty()) {
        out.push_clip(b);
        out.text(b, value, heading ? editor_theme.heading_font_size : editor_theme.control_font_size, color, heading, Font::Interface,
                 overflow);
        out.pop_clip();
    }
}

void Workspace::State::draw_icon(DrawList& out, Box b, Icon icon, Color color, float const size) {
    if (icon == Icon::None) {
        return;
    }
    auto const glyph = static_cast<wchar_t>(icon);
    out.text(b, std::wstring_view(&glyph, 1ULL), size, color, false, Font::Symbol);
}

void Workspace::State::style_button(Item& item, Icon icon, bool active, bool icon_only, bool quiet, bool dropdown) {
    auto const [left, trailing] = ui::style_button(item, editor_theme,
                                                   {.active = active,
                                                    .quiet = quiet,
                                                    .icon_only = icon_only,
                                                    .icon = static_cast<wchar_t>(icon),
                                                    .disclosure = dropdown ? static_cast<wchar_t>(Icon::ChevronDown) : L'\0'});
    if (!item.label.empty() &&
        (icon_only || TextLine(item.label, item.placement.height).width() > item.placement.width - left - trailing)) {
        tooltips.try_emplace(item.id, item.label);
    }
}

Workspace::State::Item& Workspace::State::region(Item& parent, std::string id, Role role, Box b, std::wstring name, Color color) {
    auto item = node(std::move(id), role, b, std::move(name));
    item.on_paint = [color](Item const& self, DrawList& out) { surface(out, self.bounds, color, true); };
    return parent.add(std::move(item));
}

Workspace::State::Item& Workspace::State::label(Item& parent, std::string id, Box b, std::wstring value, Color color, bool heading,
                                                TextOverflow overflow) {
    auto item = node(std::move(id), Role::Label, b, std::move(value));
    item.on_paint = [color, heading, overflow](Item const& self, DrawList& out) {
        caption(out, self.bounds, self.label, color, heading, overflow);
    };
    return parent.add(std::move(item));
}

Workspace::State::Item& Workspace::State::button(Item& parent, std::string id, Box b, std::wstring title, std::function<void()> activate,
                                                 bool const enabled, bool const active, Role role, std::wstring value) {
    auto item = node(std::move(id), role, b, std::move(title));
    item.enabled = enabled;
    item.value = std::move(value);
    if (role == Role::Toggle && (item.value == L"On" || item.value == L"Off" || item.value == L"Mixed")) {
        auto const state = item.value == L"On"      ? ui::ToggleState::On
                           : item.value == L"Mixed" ? ui::ToggleState::Mixed
                                                    : ui::ToggleState::Off;
        ui::bind_toggle(item, state, [activate = std::move(activate)](ui::ToggleState) { activate(); });
    } else {
        ui::bind_button(item, std::move(activate));
    }
    style_button(item, Icon::None, active, false, role == Role::MenuItem);
    if (!item.label.empty() && !item.value.empty() && item.role != Role::Toggle) {
        tooltips[item.id] = item.value;
    }
    return parent.add(std::move(item));
}

Workspace::State::Item& Workspace::State::command(Item& parent, Box b, std::wstring title, Action action, bool const enabled,
                                                  bool const active) {
    auto& widget = button(
        parent, action_id(action), b, std::move(title), [this, action] { send({.action = action}); }, enabled && command_available(action),
        active);
    if (auto const* command = command_descriptor(action)) {
        if (command->icon) {
            style_button(widget, static_cast<Icon>(command->icon), active);
        }
        tooltips[widget.id] = shortcut_hint(action, action == Action::Save ? save_label() : std::wstring(command->label));
    }
    return widget;
}

Workspace::State::State(platform::Window& target)
    : window(target),
      controls(tree, editor_theme, [this](bool layout_changed) { request(layout_changed); },
               {.read = [&target] { return platform::read_clipboard_text(target.handle()); },
                .write = [&target](std::wstring_view value) { return platform::write_clipboard_text(target.handle(), value); }}),
      popup_menu(tree, controls, pending_focus, [this] { request(); }) {}

void Workspace::State::commit_edit(bool discard) { controls.finish_edit(discard); }

void Workspace::State::flush_edit() { controls.flush_edit(); }

Workspace::State::Item& Workspace::State::edit_field(Item& parent, std::string id, Box b, std::wstring title, std::wstring value,
                                                     std::function<void(std::wstring)> commit, bool enabled, bool live_edit) {
    auto item = node(std::move(id), Role::TextField, b, std::move(title));
    item.enabled = enabled;
    controls.bind_text(item, std::move(value), std::move(commit), live_edit);
    return parent.add(std::move(item));
}

Workspace::State::Box Workspace::State::distance_field_bounds(Item& parent, std::string const& id, Box b) {
    float const width = std::min(b.width * .4F, 25.F);
    b.width -= width;
    label(parent, id + ".unit", {.x = b.right() + 3.F, .y = b.y, .width = width - 3.F, .height = b.height},
          wide(distance_unit_names[static_cast<std::size_t>(distance_unit)]), muted);
    return b;
}

void Workspace::State::distance_field(Item& parent, std::string id, Box b, std::wstring title, float meters, ui::Controls::SetText commit,
                                      bool enabled) {
    b = distance_field_bounds(parent, id, b);
    auto item = node(std::move(id), Role::TextField, b, std::move(title));
    item.enabled = enabled;
    ui::Controls::EditPolicy policy{};
    policy.validate = [unit = distance_unit](std::wstring_view input) { return try_parse_display_distance(input, unit).has_value(); };
    controls.bind_text(
        item, format_display_distance(meters, distance_unit),
        [unit = distance_unit, commit = std::move(commit)](std::wstring input) { commit(canonical_distance(input, unit)); },
        std::move(policy));
    parent.add(std::move(item));
}

void Workspace::State::slider(Item& parent, std::string id, Box b, std::wstring title, float value, std::function<void(float)> commit,
                              bool enabled) {
    auto item = node(std::move(id), Role::Slider, b, std::move(title));
    item.enabled = enabled;
    controls.bind_slider(item, value, std::move(commit));
    parent.add(std::move(item));
}

Workspace::State::Item& Workspace::State::scroll(Item& parent, std::string id, Box b, std::wstring title, float& offset,
                                                 float content_height) {
    auto item = node(std::move(id), Role::Panel, b, std::move(title));
    controls.bind_scroll_region(item, offset, content_height);
    return parent.add(std::move(item));
}

void Workspace::State::scrollbar(Item& parent, std::string id, Box b, float& offset, float content_height) {
    controls.add_scrollbar(parent, std::move(id), b, offset, content_height);
}

void Workspace::State::splitter(Item& parent, Box b, Splitter kind) {
    if (b.width <= 0.0F || b.height <= 0.0F) {
        return;
    }
    auto item = node(key("dock.splitter", static_cast<unsigned>(kind)), Role::Splitter, b, L"Resize dock");
    item.on_paint = [](Item const& self, DrawList& out) {
        if (self.hovered || self.captured) {
            surface(out, self.bounds, selected);
        }
    };
    auto const dimension = kind == Splitter::Drawer     ? &WorkspacePreferences::drawer_height
                           : kind == Splitter::LeftDock ? &WorkspacePreferences::left_dock_width
                                                        : &WorkspacePreferences::right_dock_width;
    ui::bind_resize(
        item, splitter_gesture,
        {.axis = kind == Splitter::Drawer ? ui::Axis::Vertical : ui::Axis::Horizontal,
         .minimum = static_cast<float>(kind == Splitter::Drawer ? WorkspaceLayout::minimum_drawer : 160),
         .reverse = kind != Splitter::LeftDock},
        [this, dimension] { return static_cast<float>(layout.*dimension); },
        [this, dimension](float value) {
            auto next = layout;
            next.*dimension = static_cast<int>(value);
            apply_layout(next, false);
        },
        [this] { send({.action = Action::SaveWorkspaceLayout}); });
    parent.add(std::move(item));
}

bool Workspace::State::structure_editable(scene::EntityId const entity) const {
    if (!entity_parents.contains(entity)) {
        return false;
    }
    if (!source_edit_name.empty()) {
        return local_source_entities.contains(entity);
    }
    auto const linked = composition_context.find(entity);
    return linked == composition_context.end() || linked->second.instance == entity;
}

bool Workspace::State::parent_allowed(scene::EntityId const entity, scene::EntityId const parent) const {
    if (!structure_editable(entity) || (parent && !structure_editable(parent))) {
        return false;
    }
    auto cursor = parent;
    for (std::size_t remaining = entity_parents.size(); cursor && remaining != 0; --remaining) {
        if (cursor == entity) {
            return false;
        }
        auto const entry = entity_parents.find(cursor);
        if (entry == entity_parents.end()) {
            return false;
        }
        cursor = entry->second;
    }
    return cursor == 0;
}

bool Workspace::State::command_available(Action action, bool explicit_entity) const {
    auto const* tab = active_tab();
    bool const  level = tab && tab->document.kind == scene::DocumentKind::Level;
    bool const  graph = tab && tab->level_state;
    bool const  selected = graph && (explicit_entity || object.has_value());
    bool const  structural = selected && (explicit_entity || structure_editable(object->id));
    switch (action) {
        case Action::ImportAssets:
            return !assets_busy;
        case Action::ContentActions:
            return content_action_available;
        case Action::DetachDocument:
            return tab && !detached_document && !detached_panel;
        case Action::RedockDocument:
            return tab && detached_document && !detached_panel;
        case Action::RetryViewportPipelines:
            return level && pipeline_failed;
        case Action::CancelCapture:
            return capture_pending;
        case Action::SaveAs:
        case Action::NewLevelViewport:
        case Action::ViewModeMenu:
        case Action::SetOutput:
        case Action::Capture:
        case Action::CaptureMenu:
        case Action::CaptureConverged:
        case Action::ToggleWalking:
        case Action::Bookmark:
        case Action::RestoreCamera:
        case Action::ResetCamera:
            return level;
        case Action::SelectTool:
        case Action::MoveTool:
        case Action::RotateTool:
        case Action::ScaleTool:
        case Action::CombinedTool:
            return graph;
        case Action::ToggleTransformSpace:
        case Action::ToggleTransformSnap:
            return graph && transform_tool != TransformTool::Select;
        case Action::FrameSelection:
            return graph && selected;
        case Action::ChooseParent:
        case Action::SetParent:
        case Action::DuplicateObject:
        case Action::DeleteObject:
            return structural;
        case Action::RenameObject:
        case Action::ToggleObjectVisibility:
            return selected;
        case Action::SelectObject:
        case Action::AddMenu:
        case Action::Inspector:
        case Action::SearchOutliner:
        case Action::ShowOutliner:
        case Action::ShowAllObjects:
            return graph;
        case Action::ProjectSettings:
        case Action::ProjectLevels:
            return project_open;
        case Action::Save:
        case Action::SaveAll:
            return project_open || active_document(scene::DocumentKind::Level) || unsaved_actions > 0;
        case Action::Undo:
            return can_undo;
        case Action::Redo:
            return can_redo;
        default:
            return true;
    }
}

void Workspace::State::send(Event event) {
    // Pending text may become the next history entry when the command is queued.
    bool const history = event.action == Action::Undo || event.action == Action::Redo;
    if (!history && !command_available(event.action, event.entity != 0)) {
        return;
    }
    switch (event.action) {
        case Action::SaveAs:
        case Action::Save:
        case Action::SaveAll:
        case Action::DetachDocument:
        case Action::RedockDocument:
        case Action::NewLevelViewport:
        case Action::Close:
        case Action::NewLevel:
        case Action::OpenFile:
        case Action::ImportAssets:
        case Action::Undo:
        case Action::Redo:
        case Action::SelectObject:
        case Action::DuplicateObject:
        case Action::RenameObject:
            flush_edit();
            break;
        default:
            break;
    }
    if (!event.view && event.action != Action::CancelCapture) {
        event.view = active_view;
    }
    if (command_sink) {
        command_sink(std::move(event));
    }
}

void Workspace::State::send_document(DocumentCommand command) {
    flush_edit();
    if (command_sink) {
        command_sink(std::move(command));
    }
}

void Workspace::State::send_panel(PanelCommand command) {
    flush_edit();
    if (command_sink) {
        command_sink(std::move(command));
    }
}

void Workspace::State::open_document(scene::DocumentKind kind, assets::AssetId id) {
    send_document({.action = DocumentAction::Open, .document = {.kind = kind, .id = id}});
}

DocumentTab const* Workspace::State::active_tab() const {
    auto const found = std::ranges::find(document_tabs, active_view, &DocumentTab::view);
    return found == document_tabs.end() ? nullptr : &*found;
}

assets::AssetId Workspace::State::active_document(scene::DocumentKind kind) const {
    auto const* tab = active_tab();
    return tab && tab->document.kind == kind ? tab->document.id : assets::AssetId{};
}

LevelDocumentViewState& Workspace::State::level_view() {
    auto const* tab = active_tab();
    return tab && tab->level_state ? *tab->level_state : empty_level_view;
}

void Workspace::State::update_title() const {
    if (detached_panel) {
        window.title(pane_names[static_cast<unsigned>(*detached_panel)]);
        return;
    }
    auto const* tab = active_tab();
    window.title(tab ? tab->title + (tab->dirty ? L" * - TajsEngine" : L" - TajsEngine") : L"TajsEngine");
}

void Workspace::State::request(bool const needs_layout) {
    rebuild = rebuild || needs_layout;
    repaint = present_dirty = true;
}

void Workspace::State::apply_layout(WorkspacePreferences value, bool const persist) {
    if (layout != value) {
        layout = value;
        if (persist) {
            send({.action = Action::SaveWorkspaceLayout});
        }
    }
    request();
}

std::wstring Workspace::State::save_label() const {
    if (!source_edit_name.empty()) {
        return L"Save Source Scene";
    }
    auto const* record = native_assets().find(active_document(scene::DocumentKind::Scene));
    return record && record->scene_document ? L"Save Scene" : L"Save All";
}

void Workspace::State::build_header(Item& root) {
    auto& title = add_window_caption(root, window, width, L"TajsEngine", 149.F);
    for (auto const& child : title.children) {
        if (child->role == Role::Button) {
            tooltips[child->id] = child->label;
        }
    }
    style_button(command(title, {.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F}, L"File", Action::Open), Icon::None, false, false,
                 false, true);
    if (width >= save_toolbar_width) {
        bool const save_all = save_label() == L"Save All";
        style_button(
            command(title, {.x = 251.0F, .y = 8.0F, .width = 76.0F, .height = 28.0F}, save_all ? L"Save All" : L"Save", Action::Save),
            save_all ? Icon::None : Icon::Save);
        auto& undo = command(title, {.x = 333.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F}, L"Undo", Action::Undo);
        style_button(undo, Icon::Undo, false, true, true);
        auto& redo = command(title, {.x = 368.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F}, L"Redo", Action::Redo);
        style_button(redo, Icon::Redo, false, true, true);
    }
    if (width >= full_toolbar_width) {
        style_button(button(
                         title, "title.add", {.x = 410.0F, .y = 8.0F, .width = 88.0F, .height = 28.0F}, L"Add",
                         [this] { send({.action = Action::AddMenu}); }, command_available(Action::AddMenu)),
                     Icon::Plus, false, false, false, true);
    }
    bool const  compact = width < compact_title_width;
    float const focus_width = compact ? 46.F : 105.F;
    float const settings_x = width - window_caption_buttons_width(window) - 36.F;
    float const controls = settings_x - focus_width - 6.F;
    auto const  name_width = TextLine(project_name, 27.0F).width() + 4.0F;
    float const label_x = std::max(width >= full_toolbar_width   ? 507.F
                                   : width >= save_toolbar_width ? 410.F
                                                                 : 254.F,
                                   (width - name_width) / 2.0F);
    if (controls > label_x + 70.0F) {
        label(title, "title.project", {.x = label_x, .y = 0.0F, .width = controls - label_x - 8.0F, .height = window_caption_height},
              project_name, muted);
    }
    style_button(command(title, {.x = controls, .y = 8.0F, .width = focus_width, .height = 28.0F}, L"Focus view",
                         Action::ToggleViewportFocus, true, focus_viewport),
                 Icon::Focus, focus_viewport, compact);
    style_button(button(title, "title.preferences", {.x = settings_x, .y = 8.0F, .width = 30.0F, .height = 28.0F}, L"Settings",
                        [this] { send({.action = Action::Preferences}); }),
                 Icon::Settings, active_tab() && active_tab()->document.kind == scene::DocumentKind::ProjectSettings, true, true);
    build_document_tabs(root);
}

void Workspace::State::build_document_tabs(Item& root) {
    auto& tabs = region(root, "workspace.documents", Role::TabList, {.x = 7.F, .y = 48.F, .width = width - 14.F, .height = 31.F},
                        L"Documents", header);
    tabs.clip_children = true;
    constexpr float margin = 4.F, min_tab = 108.F, max_tab = 176.F, close_width = 24.F;
    constexpr float action_width = 32.F;
    auto const      actions = action_width * (1.0F + (content.levels().empty() ? 0.0F : 1.0F));
    auto const      available = std::max(0.F, width - 14.F - actions - 2.F * margin);
    auto const      selected = std::ranges::find(document_tabs, active_view, &DocumentTab::view);
    auto const      index =
        selected != document_tabs.end() ? std::optional(static_cast<std::size_t>(selected - document_tabs.begin())) : std::nullopt;
    auto const strip = ui::layout_tab_strip(document_tabs.size(), index, available, min_tab, max_tab, action_width);
    auto const tab_width = std::max(strip.width, close_width + margin);
    float      x = margin;
    for (auto i = strip.visible.begin; i < strip.visible.end; ++i) {
        auto const& tab = document_tabs[i];
        auto const  active = tab.view == active_view;
        auto const  title = tab.title + (tab.dirty ? L" *" : L"");
        auto&       handle = button(
            tabs, key("document.tab", tab.view), {.x = x, .y = 2.F, .width = tab_width - close_width - margin, .height = 27.F}, title,
            [this, view = tab.view, document = tab.document] { send_document({DocumentAction::Activate, view, document}); }, true, active,
            Role::Tab);
        style_button(handle, Icon::None, active, false, true);
        bind_document_tab_drag(handle, tab);
        ui::bind_context(handle, [this, view = tab.view, document = tab.document](Box anchor) {
            open_menu("menu.document.tab", anchor, {{.id = "document.detach", .label = L"Detach window", .choose = [this, view, document] {
                                                         send_document({DocumentAction::Detach, view, document});
                                                     }}});
        });
        style_button(button(tabs, key("document.close", tab.view),
                            {.x = x + tab_width - close_width - margin, .y = 2.F, .width = close_width, .height = 27.F},
                            L"Close " + tab.title,
                            [this, view = tab.view, document = tab.document] { send_document({DocumentAction::Close, view, document}); }),
                     Icon::Close, active, true, true);
        x += tab_width;
    }
    if (strip.overflow) {
        style_button(button(tabs, "document.choose", {.x = x, .y = 2.F, .width = action_width - margin, .height = 27.F}, L"Open documents",
                            [this] {
                                auto const* anchor = tree.find("document.choose");
                                if (!anchor) {
                                    return;
                                }
                                std::vector<MenuItem> items;
                                for (auto const& tab : document_tabs) {
                                    items.push_back({.id = key("document.choose", tab.view),
                                                     .label = tab.title + (tab.dirty ? L" *" : L""),
                                                     .choose = [this, view = tab.view, document = tab.document] {
                                                         send_document({DocumentAction::Activate, view, document});
                                                     }});
                                }
                                open_menu("menu.documents", anchor->bounds, std::move(items), true);
                            }),
                     Icon::More, false, true, true);
        x += action_width;
    }
    if (!content.levels().empty()) {
        style_button(button(tabs, "document.browse_levels", {.x = x, .y = 2.F, .width = action_width - margin, .height = 27.F},
                            L"Browse project levels", [this] { send({.action = Action::ProjectLevels, .index = 1}); }),
                     Icon::List, false, true, true);
        x += action_width;
    }
    style_button(command(tabs, {.x = x, .y = 2.F, .width = action_width - margin, .height = 27.F}, L"New Scene", Action::NewLevel),
                 Icon::Plus, false, true, true);
    ui::bind_tabs(tabs, tree, index ? key("document.tab", active_view) : std::string{});
}

void Workspace::State::build_terrain_toolbar(Item& root, LevelDocumentViewState& level, Box area) {
    constexpr float      band = 35.F;
    bool const           sculpt = level.terrain_sculpt;
    constexpr std::array modes{L"Raise", L"Lower", L"Smooth", L"Flatten", L"Cut", L"Fill", L"Slope", L"Paint", L"Foliage"};
    float const          width = sculpt ? std::min(370.F, area.width) : 90.F;
    bool const           flatten = level.terrain_brush.mode == assets::TerrainBrushMode::Flatten;
    bool const           cutout =
        level.terrain_brush.mode == assets::TerrainBrushMode::Cut || level.terrain_brush.mode == assets::TerrainBrushMode::Fill;
    bool const  painting = level.terrain_brush.mode == assets::TerrainBrushMode::Paint;
    bool const  foliage = level.terrain_brush.mode == assets::TerrainBrushMode::Foliage;
    auto const  max_columns = std::clamp(static_cast<std::size_t>((width - 6.F) / 51.F), std::size_t{2}, modes.size());
    auto const  rows = (modes.size() + max_columns - 1U) / max_columns;
    auto const  columns = (modes.size() + rows - 1U) / rows;
    float const field_top = 35.F + 25.F * static_cast<float>(rows);
    float const height = sculpt ? field_top + (painting ? 112.F : flatten ? 74.F : 38.F) : band;
    auto&       terrain =
        region(root, "viewport.terrain", Role::Group, {.x = area.x, .y = area.bottom() - height, .width = width, .height = height},
               L"Terrain sculpt", viewport_overlay);
    terrain.block_input = true;
    terrain.clip_children = true;
    auto& toggle = button(
        terrain, "viewport.terrain.toggle", {.x = 3.F, .y = 3.F, .width = 84.F, .height = 29.F}, L"Sculpt",
        [this, &level] {
            level.terrain_sculpt = !level.terrain_sculpt;
            if (terrain_input) {
                terrain_input({.type = InputType::PointerLeave}, {});
            }
            request();
        },
        true, false, Role::Toggle, sculpt ? L"On" : L"Off");
    style_button(toggle, Icon::None, sculpt);
    tooltips[toggle.id] = L"Drag the selected terrain to sculpt. Escape cancels the stroke.";
    if (!sculpt) {
        return;
    }
    if (foliage) {
        auto const* mesh = native_assets().find(level.foliage_mesh);
        auto&       picker = button(terrain, "viewport.terrain.foliage_mesh", {.x = 90.F, .y = 3.F, .width = width - 93.F, .height = 29.F},
                                    mesh ? wide(mesh->name) : L"Choose mesh…", [this, &level] {
                                  open_asset_choices(
                                      "menu.terrain.foliage_mesh", "viewport.terrain.foliage_mesh",
                                      [](assets::AssetRecord const& record) {
                                          auto const* mesh = record.get<assets::StaticMeshAsset>();
                                          return mesh && !mesh->terrain;
                                      },
                                      [this, &level](assets::AssetId id) {
                                          level.foliage_mesh = id;
                                          request();
                                      });
                                    });
        picker.value = mesh ? wide(mesh->name) : L"None";
    } else if (!cutout) {
        auto const* texture = native_assets().find(level.terrain_brush_texture);
        auto&       picker = button(terrain, "viewport.terrain.brush_mask", {.x = 90.F, .y = 3.F, .width = width - 93.F, .height = 29.F},
                                    texture ? wide(texture->name) : L"Round brush", [this, &level] {
                                  open_asset_choices(
                                      "menu.terrain.brush_mask", "viewport.terrain.brush_mask",
                                      [](assets::AssetRecord const& record) { return record.kind() == assets::AssetKind::Texture2D; },
                                      [this, &level](assets::AssetId id) {
                                          try {
                                              auto const* record = native_assets().find(id);
                                              auto const* texture = record ? record->get<assets::Texture2DAsset>() : nullptr;
                                              if (!texture || !texture->image) {
                                                  throw std::invalid_argument("Choose a texture with image data.");
                                              }
                                              level.terrain_brush.mask = std::make_shared<core::RgbaImage>(
                                                  assets::decoded_texture(texture->image->encoded, 1024U));
                                              level.terrain_brush_texture = id;
                                          } catch (std::exception const& error) {
                                              status = wide(error.what());
                                          }
                                          request();
                                      },
                                      {{.id = "asset.choice.round_brush", .label = L"Round brush", .choose = [this, &level] {
                                            level.terrain_brush.mask.reset();
                                            level.terrain_brush_texture = {};
                                            request();
                                        }}});
                                    });
        picker.value = texture ? wide(texture->name) : L"Round brush";
        tooltips[picker.id] = L"Choose a texture to shape the brush. White applies the brush and black or transparent pixels mask it.";
    }
    float const mode_width = (width - 6.F) / static_cast<float>(columns);
    for (std::size_t index = 0; index < modes.size(); ++index) {
        auto const mode = static_cast<assets::TerrainBrushMode>(index);
        bool const active = mode == level.terrain_brush.mode;
        auto&      mode_button = button(
            terrain, "viewport.terrain.mode." + std::to_string(index),
            {.x = 3.F + mode_width * static_cast<float>(index % columns),
             .y = 34.F + 25.F * static_cast<float>(index / columns),
             .width = mode_width,
             .height = 25.F},
            modes[index],
            [this, &level, mode] {
                level.terrain_brush.mode = mode;
                request();
            },
            true, false, Role::Toggle, active ? L"On" : L"Off");
        style_button(mode_button, Icon::None, active);
        if (mode == assets::TerrainBrushMode::Cut || mode == assets::TerrainBrushMode::Fill) {
            tooltips[mode_button.id] = mode == assets::TerrainBrushMode::Cut ? L"Cut holes through the terrain. Control-drag fills them."
                                                                             : L"Fill terrain cutouts. Control-drag cuts new holes.";
        }
        if (mode == assets::TerrainBrushMode::Slope) {
            tooltips[mode_button.id] = L"Drag between two heights to grade a straight slope.";
        }
        if (mode == assets::TerrainBrushMode::Paint) {
            tooltips[mode_button.id] = L"Paint the chosen material, tint, or roughness. Control-drag restores the selected channel.";
        }
        if (mode == assets::TerrainBrushMode::Foliage) {
            tooltips[mode_button.id] = L"Drag to place foliage in this Level. Control-drag removes it.";
        }
    }
    auto const field = [&](std::string const& id, wchar_t const* name, float assets::TerrainBrush::* member, Box bounds) {
        auto const key = "viewport.terrain." + id;
        label(terrain, key + ".label", {.x = bounds.x, .y = bounds.y, .width = bounds.width, .height = 13.F}, name);
        bounds.y += 14.F;
        bounds.height = 21.F;
        bool const weight = member == &assets::TerrainBrush::paint_strength;
        auto       commit = [this, &level, member, weight](std::wstring next) {
            float const value = scene::parse_finite_number(utf8(next));
            if (weight && (value < 0.F || value > 1.F)) {
                throw std::invalid_argument("Enter a paint weight between zero and one.");
            }
            if ((member == &assets::TerrainBrush::radius_m && value <= 0.F) ||
                (member == &assets::TerrainBrush::strength_m && value < 0.F)) {
                throw std::invalid_argument("Brush radius must be positive and height per dab cannot be negative.");
            }
            level.terrain_brush.*member = value;
            request();
        };
        if (weight) {
            edit_field(terrain, key, bounds, name, number(level.terrain_brush.*member), std::move(commit));
        } else {
            distance_field(terrain, key, bounds, name, level.terrain_brush.*member, std::move(commit));
        }
    };
    float const field_width = (width - 12.F) * .5F;
    field("radius", L"Radius", &assets::TerrainBrush::radius_m, {.x = 3.F, .y = field_top, .width = field_width});
    if (painting) {
        field("paint_strength", L"Paint weight", &assets::TerrainBrush::paint_strength,
              {.x = 9.F + field_width, .y = field_top, .width = field_width});
    } else if (foliage) {
        Box const box{.x = 9.F + field_width, .y = field_top, .width = field_width, .height = 13.F};
        label(terrain, "viewport.terrain.foliage_spacing.label", box, L"Spacing");
        distance_field(terrain, "viewport.terrain.foliage_spacing", {.x = box.x, .y = box.y + 14.F, .width = box.width, .height = 21.F},
                       L"Foliage spacing", level.foliage_spacing_m, [this, &level](std::wstring next) {
                           auto const spacing = scene::parse_finite_number(utf8(next));
                           if (spacing < .25F || spacing > 100'000.F) {
                               throw std::invalid_argument("Foliage spacing must be between 0.25 m and 100 km.");
                           }
                           level.foliage_spacing_m = spacing;
                           request();
                       });
    } else if (!cutout) {
        field("strength", L"Height per dab", &assets::TerrainBrush::strength_m,
              {.x = 9.F + field_width, .y = field_top, .width = field_width});
    }
    if (painting) {
        constexpr std::array channels{assets::TerrainPaintChannel::Material, assets::TerrainPaintChannel::Tint,
                                      assets::TerrainPaintChannel::Roughness};
        constexpr std::array titles{L"Material", L"Tint", L"Roughness"};
        float const          third = (width - 12.F) / 3.F;
        for (unsigned index = 0; index < channels.size(); ++index) {
            auto const key = "viewport.terrain.paint_channel." + std::to_string(index);
            auto&      control = button(
                terrain, key, {.x = 3.F + index * (third + 3.F), .y = field_top + 38.F, .width = third, .height = 24.F}, titles[index],
                [this, &level, channel = channels[index]] {
                    level.terrain_brush.paint_channel = channel;
                    request();
                },
                true, false, Role::Toggle, level.terrain_brush.paint_channel == channels[index] ? L"On" : L"Off");
            style_button(control, Icon::None, level.terrain_brush.paint_channel == channels[index]);
        }
        if (level.terrain_brush.paint_channel == assets::TerrainPaintChannel::Material) {
            for (unsigned layer = 0U; layer < 2U; ++layer) {
                auto const key = "viewport.terrain.paint_layer." + std::to_string(layer);
                auto&      control = button(
                    terrain, key, {.x = 3.F + layer * (field_width + 6.F), .y = field_top + 66.F, .width = field_width, .height = 24.F},
                    L"Layer " + std::to_wstring(layer + 1U),
                    [this, &level, layer] {
                        level.terrain_brush.paint_layer = layer;
                        request();
                    },
                    true, false, Role::Toggle, level.terrain_brush.paint_layer == layer ? L"On" : L"Off");
                style_button(control, Icon::None, level.terrain_brush.paint_layer == layer);
            }
        } else if (level.terrain_brush.paint_channel == assets::TerrainPaintChannel::Tint) {
            constexpr std::array names{L"Red", L"Green", L"Blue"};
            for (unsigned c = 0; c < 3U; ++c) {
                auto const key = "viewport.terrain.tint." + std::to_string(c);
                label(terrain, key + ".label", {.x = 3.F + c * (third + 3.F), .y = field_top + 65.F, .width = third, .height = 13.F},
                      names[c]);
                edit_field(terrain, key, {.x = 3.F + c * (third + 3.F), .y = field_top + 79.F, .width = third, .height = 21.F}, names[c],
                           number(level.terrain_brush.paint_tint[c]), [this, &level, c](std::wstring next) {
                               auto const value = scene::parse_finite_number(utf8(next));
                               if (value < 0.F || value > 1.F)
                                   throw std::invalid_argument("Tint must be between zero and one.");
                               level.terrain_brush.paint_tint[c] = value;
                               request();
                           });
            }
        } else {
            label(terrain, "viewport.terrain.roughness.label", {.x = 3.F, .y = field_top + 65.F, .width = width - 6.F, .height = 13.F},
                  L"Roughness offset (-1 to 1)");
            edit_field(terrain, "viewport.terrain.roughness", {.x = 3.F, .y = field_top + 79.F, .width = width - 6.F, .height = 21.F},
                       L"Roughness offset", number(level.terrain_brush.paint_roughness), [this, &level](std::wstring next) {
                           auto const value = scene::parse_finite_number(utf8(next));
                           if (value < -1.F || value > 1.F)
                               throw std::invalid_argument("Roughness offset must be between -1 and 1.");
                           level.terrain_brush.paint_roughness = value;
                           request();
                       });
        }
    }
    if (flatten) {
        field("height", L"Flatten height", &assets::TerrainBrush::target_height_m, {.x = 3.F, .y = field_top + 36.F, .width = field_width});
        tooltips["viewport.terrain.height"] = L"Control-click the terrain to sample its height.";
    }
}

void Workspace::State::build_overview(Item& root, Box area) {
    if (area.width < 64.F || area.height < 30.F) {
        return;
    }
    auto&      panel = region(root, "workspace.overview", Role::Panel, area, L"Project overview");
    auto const w = std::min(area.width - 36.F, 570.F);
    auto const x = (area.width - w) * .5F;
    auto const inset = std::clamp(area.height * .08F, 10.F, 46.F);
    bool const stacked = w < 260.F;
    auto const cell = stacked ? w : (w - 8.F) * .5F;
    auto&      list = panel.add(node("overview.list", Role::Panel, {x, 0.F, w, area.height}, L"Project documents"));
    float      y = inset;
    auto       heading = [&](std::string id, std::wstring name) {
        label(list, std::move(id), {0.F, y, w, 28.F}, std::move(name), text, true);
        y += 34.F;
    };
    heading("workspace.no_document", L"Project overview");
    style_button(button(list, "overview.new", {0.F, y, cell, 30.F}, L"New Level", [this] { send({.action = Action::NewLevel}); }),
                 Icon::Plus);
    if (stacked) {
        y += 36.F;
    }
    style_button(button(list, "overview.open", {stacked ? 0.F : cell + 8.F, y, cell, 30.F}, L"Open document",
                        [this] { send({.action = Action::OpenFile}); }),
                 Icon::FolderOpen);
    y += 48.F;
    auto entry = [&](std::string id, scene::DocumentKey key, std::wstring name) {
        style_button(button(list, std::move(id), {0.F, y, w, 28.F}, std::move(name), [this, key] { open_document(key.kind, key.id); }),
                     key.kind == scene::DocumentKind::Level ? Icon::Globe : Icon::Box, false, false, true);
        y += 31.F;
    };
    bool first = true;
    for (auto const key : recent_documents) {
        std::wstring name;
        if (key.kind == scene::DocumentKind::Level) {
            auto const found = std::ranges::find_if(content.levels(), [&](auto const& item) { return item.metadata.id == key.id; });
            if (found == content.levels().end()) {
                continue;
            }
            name = wide(found->metadata.name);
        } else if (auto const* record = native_assets().find(key.id)) {
            name = wide(record->name);
        } else {
            continue;
        }
        if (first) {
            heading("overview.recent", L"Recent documents");
            first = false;
        }
        entry("overview.recent." + assets::asset_id_string(key.id), key, std::move(name));
    }
    if (!first) {
        y += 12.F;
    }
    heading("overview.levels", L"Project Levels");
    for (auto const& item : content.levels()) {
        auto const id = item.metadata.id;
        entry("overview.level." + assets::asset_id_string(id), {scene::DocumentKind::Level, id},
              wide(item.metadata.name) + (id == content.startup() ? L"  ·  Startup" : L""));
    }
    if (content.levels().empty()) {
        label(list, "overview.empty", {0.F, y, w, 26.F}, L"No Levels yet", muted);
        y += 30.F;
    }
    controls.layout_scroll_content(list, overview_scroll, y + inset);
    scrollbar(panel, "overview.scroll", {area.width - 12.F, 0.F, 10.F, area.height}, overview_scroll, y + inset);
}

void Workspace::State::build_viewport(Item& root) {
    auto const v = box(regions_.viewport);
    if (v.width <= 0.0F || v.height <= 0.0F) {
        return;
    }

    region(root, "viewport.frame", Role::Panel, box(regions_.viewport_frame), L"Viewport");
    auto const* tab = active_tab();
    auto const  level = tab ? tab->level_state : nullptr;
    bool const  sculpt = level && level->terrain_sculpt_available && level->terrain_sculpt;
    auto        image = node("viewport.image", Role::Image, v, L"Live scene viewport");
    if (sculpt) {
        image.on_input = [this](Item& item, InputEvent const& event) {
            if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
                flush_edit();
            }
            auto const reply = terrain_input ? terrain_input(event, item.bounds) : InputReply::Ignored;
            if (event.type == InputType::PointerDown && event.control && reply == InputReply::Handled) {
                request();
            }
            return reply;
        };
    }
    image.on_paint = [](Item const& self, DrawList& out) {
        surface(out, self.bounds, canvas);
        out.image(self.bounds, Workspace::viewport_texture, {.x = 0.0F, .y = 0.0F, .width = 1.0F, .height = 1.0F},
                  {.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F}, 8.0F);
    };
    root.add(std::move(image));

    constexpr float inset = 10.0F;
    constexpr float gap = 8.0F;
    constexpr float band = 35.0F;
    constexpr float performance_width = 152.0F;
    float const     left = v.x + inset;
    float const     top_row = v.y + inset;
    float const     right = v.right() - inset;
    float const     available = right - left;
    if (available < 148.0F || v.height < 2.0F * band + 2.0F * inset) {
        return;
    }
    float const middle = v.x + v.width * .5F;
    bool const  transforming = !sculpt && transform_tool != TransformTool::Select;
    bool const  stacked_tools = transforming && available < 302.0F;
    float const tools_width = transforming && !stacked_tools ? 302.0F : 171.0F;
    float const tools_height = stacked_tools ? 2.0F * band : band;
    bool const  tools_on_top = available >= 156.0F + gap + tools_width;
    float const output_width = std::min(214.0F, tools_on_top ? available - gap - tools_width : available);
    bool const  performance_on_top = available >= output_width + tools_width + performance_width + 2.0F * gap;
    float const tools_left = tools_on_top ? std::clamp(middle - tools_width * .5F, left + output_width + gap,
                                                       right - tools_width - (performance_on_top ? performance_width + gap : 0.0F))
                                          : left;
    float const tools_top = tools_on_top ? top_row : top_row + band + gap;
    float const performance_top = performance_on_top ? top_row : tools_top + tools_height + gap;
    auto const  group = [&](std::string id, Box bounds, std::wstring title) -> Item& {
        auto& item = region(root, std::move(id), Role::Group, bounds, std::move(title), viewport_overlay);
        item.block_input = true;
        item.clip_children = true;
        return item;
    };
    auto const icon_button = [&](Item& parent, Box bounds, Action action, Icon icon, std::wstring name, std::wstring hint,
                                 bool const enabled = true, bool const active = false) {
        auto& widget = command(parent, bounds, std::move(name), action, enabled, active);
        style_button(widget, icon, active, true, true);
        tooltips[widget.id] = shortcut_hint(action, std::move(hint));
    };

    auto& output_group = group("viewport.output", {.x = left, .y = top_row, .width = output_width, .height = band}, L"Viewport output");
    auto const output = renderer::outputs[static_cast<unsigned>(frame.output)].name;
    auto&      output_button = command(output_group, {.x = 3.0F, .y = 3.0F, .width = output_width - 6.0F, .height = band - 6.0F},
                                       std::wstring(L"Output: ") + output, Action::ViewModeMenu);
    output_button.value = output;
    tooltips[output_button.id] =
        shortcut_hint(Action::ViewModeMenu, L"Choose viewport output. " + std::wstring(view_catalog::hint(frame.output).legend));
    output_button.on_paint = [](Item const& self, DrawList& out) {
        auto const b = self.bounds;
        if (self.hovered || self.focused) {
            surface(out, b, selected, self.focused);
        }
        draw_icon(out, {.x = b.x + 4.0F, .y = b.y, .width = 22.0F, .height = b.height}, Icon::Image);
        draw_icon(out, {.x = b.right() - 24.0F, .y = b.y, .width = 21.0F, .height = b.height}, Icon::ChevronDown, muted, 13.0F);
        Box const   title{.x = b.x + 30.0F, .y = b.y, .width = b.width - 56.0F, .height = b.height};
        auto const& display = TextLine(self.label, b.height).width() <= title.width ? self.label : self.value;
        caption(out, title, display);
    };

    auto& tools =
        group("viewport.toolbar", {.x = tools_left, .y = tools_top, .width = tools_width, .height = tools_height}, L"Transform tools");
    icon_button(tools, {.x = 3.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::SelectTool, Icon::Select, L"Select", L"Select tool",
                true, transform_tool == TransformTool::Select);
    icon_button(tools, {.x = 36.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::MoveTool, Icon::Move, L"Move", L"Move tool", true,
                transform_tool == TransformTool::Move);
    icon_button(tools, {.x = 69.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::RotateTool, Icon::Reset, L"Rotate", L"Rotate tool",
                true, transform_tool == TransformTool::Rotate);
    icon_button(tools, {.x = 102.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::ScaleTool, Icon::Frame, L"Scale", L"Scale tool",
                true, transform_tool == TransformTool::Scale);
    icon_button(tools, {.x = 135.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::CombinedTool, Icon::Hierarchy,
                L"Combined transform", L"Combined transform. Drag lines to move, rings to rotate, or endpoint handles to scale.", true,
                transform_tool == TransformTool::Combined);
    if (transforming) {
        float const x = stacked_tools ? 3.0F : 171.0F;
        float const y = stacked_tools ? band + 3.0F : 3.0F;
        auto&       space =
            command(tools, {.x = x, .y = y, .width = 74.0F, .height = 29.0F}, local ? L"Local" : L"World", Action::ToggleTransformSpace);
        style_button(space, Icon::Globe, false, false, true);
        tooltips[space.id] = shortcut_hint(Action::ToggleTransformSpace, L"Switch between local and world transform axes");
        auto& snapping =
            command(tools, {.x = x + 77.0F, .y = y, .width = 51.0F, .height = 29.0F}, L"Snap", Action::ToggleTransformSnap, true, snap);
        style_button(snapping, Icon::None, snap, false, true);
        snapping.value = snap ? L"On" : L"Off";
        tooltips[snapping.id] = shortcut_hint(Action::ToggleTransformSnap, L"Snap in 0.25 m, 15°, and 10% steps");
    }

    bool const  side_brush = sculpt && available >= 802.F;
    float const footer_space = available - (side_brush ? 370.F + gap : 0.F);
    float const axis_inset = footer_space >= 455.F ? 86.F : 0.F;
    float const footer_left = left + axis_inset;
    float const footer_width = footer_space - axis_inset;
    float const controls_width = std::min(footer_width, 196.F);
    bool const  stack_camera = footer_width < controls_width + gap + 148.F;
    if (sculpt) {
        auto const bottom = v.bottom() - inset - (pipeline_status.empty() ? 0.F : band + gap) -
                            (side_brush ? 0.F : (stack_camera ? 2.F : 1.F) * (band + gap));
        build_terrain_toolbar(root, *level,
                              {.x = side_brush ? right - 370.F : left, .y = top_row, .width = available, .height = bottom - top_row});
    }

    auto badge =
        node("viewport.metrics", Role::Group,
             {.x = right - performance_width, .y = performance_top, .width = performance_width, .height = 43.0F}, L"Viewport performance");
    badge.on_paint = [this](Item const& self, DrawList& out) {
        if (!timing.empty() || !gpu_timing.empty()) {
            surface(out, self.bounds, viewport_overlay, true);
        }
    };
    auto& performance = root.add(std::move(badge));
    label(performance, "viewport.timing", {.x = 10.0F, .y = 0.0F, .width = performance_width - 18.0F, .height = 24.0F}, timing, live, true);
    tooltips["viewport.timing"] = L"CPU cadence between host Present returns; not observed display FPS.";
    if (gpu_timings && (!diagnostics_view || diagnostics_view->settings.show_hud)) {
        label(performance, "viewport.gpu_timing", {.x = 10.0F, .y = 22.0F, .width = performance_width - 18.0F, .height = 18.0F},
              gpu_timing.empty() ? L"Scene GPU —" : gpu_timing);
    }

    bool const  stack_fallback = !performance_on_top && available < performance_width + gap + 154.0F;
    float const fallback_top = stack_fallback ? performance_top + 43.0F + gap : tools_top + band + gap;
    float const fallback_space = available - (performance_on_top || stack_fallback ? 0.0F : performance_width + gap);
    float const fallback_width = std::min(375.0F, fallback_space);
    if (!pipeline_status.empty()) {
        float const width = std::min(430.F, available);
        auto&       pipeline = group("viewport.pipeline", {.x = left, .y = v.bottom() - band - inset, .width = width, .height = band},
                                     L"Viewport pipeline preparation");
        auto const  message = pipeline_failed ? L"Viewport pipeline failed" : L"Preparing viewport pipelines…";
        label(pipeline, "viewport.pipeline.status", {.x = 9.F, .y = 0.F, .width = width - (pipeline_failed ? 78.F : 18.F), .height = band},
              message, pipeline_failed ? warning : live);
        tooltips["viewport.pipeline.status"] = pipeline_status;
        if (pipeline_failed) {
            auto& retry = command(pipeline, {.x = width - 63.F, .y = 3.F, .width = 60.F, .height = band - 6.F}, L"Retry",
                                  Action::RetryViewportPipelines);
            style_button(retry, Icon::None, false, false, true);
            tooltips[retry.id] = pipeline_status;
        }
    }
    auto& fallback_chip =
        label(root, "viewport.fallback", {.x = left, .y = fallback_top, .width = fallback_width, .height = 29.0F}, fallback, warning);
    fallback_chip.on_paint = [](Item const& self, DrawList& out) {
        if (self.label.empty()) {
            return;
        }
        auto const b = self.bounds;
        surface(out, b, viewport_overlay, true);
        caption(out, {.x = b.x + 9.0F, .y = b.y, .width = b.width - 18.0F, .height = b.height}, self.label, warning);
    };
    if (!source_edit_name.empty() && available >= 250.F) {
        float const width = std::min(390.F, available);
        auto&       context =
            group("viewport.source_edit", {.x = left, .y = fallback_top + (fallback.empty() ? 0.F : band), .width = width, .height = band},
                  L"Source editing");
        label(context, "viewport.source_edit.name", {.x = 9.F, .y = 0.F, .width = width - 63.F, .height = band},
              L"Editing source · " + source_edit_name, accent);
        button(context, "viewport.source_edit.exit", {.x = width - 55.F, .y = 4.F, .width = 48.F, .height = 27.F}, L"Exit",
               [this] { send_asset({.action = AssetAction::ExitSourceContext}); });
        tooltips["viewport.source_edit.name"] = L"Edits and Save target the source Scene. Linked instances pick up the changes.";
    }

    constexpr float sample_width = 124.0F;
    bool const      path = renderer::frame_uses_path_transport(frame);
    bool const      nav = level && level->navigation_tools;
    auto const      bottom_row = v.bottom() - inset - band - (pipeline_status.empty() ? 0.F : band + gap);
    auto&           bottom = group("viewport.footer", {footer_left, bottom_row, controls_width, band}, L"Viewport actions");
    icon_button(bottom, {.x = 3.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::CaptureMenu, Icon::Camera, L"Capture PNG",
                L"Save a snapshot or export a converged PNG");
    icon_button(bottom, {.x = 36.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::FrameSelection, Icon::Frame, L"Frame selection",
                L"Frame selection", selection >= 0);
    auto& mode = button(bottom, "viewport.mode", {70.F, 3.F, controls_width - 73.F, 29.F},
                        sculpt ? L"Terrain"
                        : nav  ? L"Navigation"
                               : L"Select",
                        [this, level] {
                            auto const* anchor = tree.find("viewport.mode");
                            if (!anchor || !level) {
                                return;
                            }
                            auto const choose = [this, level](bool terrain, bool navigation) {
                                level->terrain_sculpt = terrain;
                                level->navigation_tools = navigation;
                                if (terrain_input) {
                                    terrain_input({.type = InputType::PointerLeave}, {});
                                }
                                request();
                            };
                            open_menu("menu.viewport.mode", anchor->bounds,
                                      {{.id = "mode.select", .label = L"Select", .choose = [choose] { choose(false, false); }},
                                       {.id = "mode.terrain",
                                        .label = L"Terrain",
                                        .choose = [choose] { choose(true, false); },
                                        .enabled = level->terrain_sculpt_available,
                                        .tooltip = L"Select a terrain to sculpt or paint."},
                                       {.id = "mode.navigation", .label = L"Navigation", .choose = [choose] { choose(false, true); }}},
                                      false, true);
                        });
    style_button(mode, Icon::None, false, false, true, true);
    tooltips[mode.id] = L"Choose viewport tools";
    float const camera_width = stack_camera ? std::min(240.F, footer_width) : std::min(240.F, footer_width - controls_width - gap);
    auto const  camera_y = stack_camera ? bottom_row - band - gap : bottom_row;
    build_camera_toolbar(root, {stack_camera ? footer_left : footer_left + controls_width + gap, camera_y, camera_width, band});
    if (nav) {
        float const nav_width = std::min(footer_width, 375.F);
        bool const  compact = nav_width < 362.F;
        float const row_height = compact ? band * 2.F : band;
        auto&       palette =
            group("viewport.navigation", {footer_left, camera_y - gap - row_height, nav_width, row_height}, L"Navigation tools");
        button(palette, "viewport.navigation.settings", {3.F, 3.F, 82.F, 29.F}, L"Bounds…", [this] {
            auto const nav = navigation_settings.value_or(scene::NavigationSettings{.bounds = {{-10, -5, -10}, {10, 10, 10}}});
            auto const initial = std::format(L"{} {} {}  {} {} {}  {} {} {} {} {}", nav.bounds.min.x, nav.bounds.min.y, nav.bounds.min.z,
                                             nav.bounds.max.x, nav.bounds.max.y, nav.bounds.max.z, nav.cell_m, nav.agent_height_m,
                                             nav.agent_radius_m, nav.step_m, nav.slope_degrees);
            ask_asset_text(L"Navigation: min XYZ, max XYZ, cell, height, radius, step, slope", initial,
                           [this](std::wstring value) { send_asset({.action = AssetAction::SetNavigation, .value = std::move(value)}); });
        });
        button(palette, "viewport.navigation.bake", {87.F, 3.F, 56.F, 29.F}, L"Bake",
               [this] { send_asset({.action = AssetAction::BakeNavigation}); });
        float const dx = compact ? 3.F : 145.F;
        float const dy = compact ? 38.F : 3.F;
        float const cell = (nav_width - dx - 3.F) / 3.F;
        button(
            palette, "viewport.navigation.exclude", {dx, dy, cell, 29.F}, L"Exclude",
            [this] { send_asset({.action = AssetAction::ExcludeNavigationSelection}); }, selection >= 0);
        tooltips["viewport.navigation.exclude"] = L"Exclude the selected object's world bounds from navigation";
        button(palette, "viewport.navigation.clear", {dx + cell, dy, cell, 29.F}, L"Clear",
               [this] { send_asset({.action = AssetAction::ClearNavigationExclusions}); });
        tooltips["viewport.navigation.clear"] = L"Clear navigation exclusions";
        command(palette, {dx + cell * 2.F, dy, cell, 29.F}, L"Walk", Action::ToggleWalking);
    }
    if (path) {
        float const samples_y =
            sculpt || nav || footer_width < controls_width + camera_width + sample_width + 2.F * gap ? performance_top + 45.F : bottom_row;
        auto& samples = label(root, "viewport.samples", {.x = right - sample_width, .y = samples_y, .width = sample_width, .height = band},
                              sample_progress);
        samples.on_paint = [](Item const& self, DrawList& out) {
            if (self.label.empty()) {
                return;
            }
            auto const b = self.bounds;
            surface(out, b, viewport_overlay, true);
            caption(out, {.x = b.x + 12.0F, .y = b.y, .width = b.width - 24.0F, .height = b.height}, self.label, text, true);
        };
    }
}

std::optional<ui::Dock> Workspace::State::dock_target(DockPanel panel, Point position) const {
    const std::array zones{ui::DockDropZone{ui::Dock::Left, box(regions_.left_dock.tabs)},
                           ui::DockDropZone{ui::Dock::Right, box(regions_.right_dock.tabs)},
                           ui::DockDropZone{ui::Dock::Bottom, box(regions_.drawer_tabs)}};
    auto const       all = std::span{zones};
    auto const       eligible = panel == DockPanel::Content ? all : panel >= DockPanel::OutputLog ? all.last(1) : all.first(2);
    return ui::dock_drop_target(box(regions_.viewport_frame), dock_drop_size, eligible, position);
}

Workspace::State::Box Workspace::State::dock_preview_bounds(DockPanel panel, ui::Dock side) const {
    auto docks = layout;
    bool diagnostics = diagnostics_visible;
    assign_panel(docks, diagnostics, panel, dock_side(side));
    auto floating = floating_panels;
    floating.reset(static_cast<unsigned>(panel));
    RECT const           client{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    auto const           predicted = visible_layout(client, docks, false, diagnostics, floating);
    constexpr std::array areas{&WorkspaceLayout::outliner, &WorkspaceLayout::details, &WorkspaceLayout::assets,
                               &WorkspaceLayout::output_log, &WorkspaceLayout::diagnostics};
    auto                 area = predicted.*areas[static_cast<unsigned>(panel)];
    if (IsRectEmpty(&area)) {
        return {};
    }
    auto const strip = side == ui::Dock::Bottom              ? predicted.drawer_tabs
                       : area.left < predicted.viewport.left ? predicted.left_dock.tabs
                                                             : predicted.right_dock.tabs;
    area.top = strip.top;
    return box(area);
}

bool Workspace::State::document_drag_out(Point point) const {
    return point.y < 38.F || point.y > 89.F || point.x < 0.F || point.x >= width;
}

void Workspace::State::bind_document_tab_drag(Item& item, DocumentTab const& tab) {
    ui::bind_drag(
        item, document_drag, [this, title = tab.title](std::optional<Point> point) { preview_tab_drag(point, title); },
        [this, view = tab.view, document = tab.document](Point point) {
            if (detached_document) {
                if (auto const screen = window.screen_point(point); screen && document_dock_target && document_dock_target(*screen)) {
                    send_document({DocumentAction::Dock, view, document, screen});
                }
            } else if (document_drag_out(point)) {
                send_document({DocumentAction::Detach, view, document, window.screen_point(point)});
            }
        });
}

void Workspace::State::preview_tab_drag(std::optional<Point> point, std::wstring const& title, std::optional<DockPanel> panel) {
    drag_card.reset();
    if (point) {
        auto const screen = window.screen_point(*point);
        DragCard   preview{.point = *point, .title = title, .action = L"Float as a window", .floating = true};
        if (panel) {
            if (auto const side = dock_target(*panel, *point)) {
                preview.destination = dock_preview_bounds(*panel, *side);
                preview.action = *side == ui::Dock::Bottom ? L"Dock in drawer" : *side == ui::Dock::Left ? L"Dock left" : L"Dock right";
                preview.floating = false;
            }
        } else if (detached_document) {
            bool const dock = screen && document_dock_target && document_dock_target(*screen);
            preview.action = dock ? L"Dock in Documents" : L"No docking target";
            preview.floating = false;
            preview.color = dock ? accent : warning;
        } else if (!document_drag_out(*point)) {
            preview.action = L"Keep in Documents";
            preview.floating = false;
        }
        if (tab_drag_preview) {
            preview.native = tab_drag_preview(screen, title, preview.action, preview.floating);
        }
        drag_card = std::move(preview);
    } else if (tab_drag_preview) {
        tab_drag_preview(std::nullopt, {}, {}, false);
    }
    request(false);
}

void Workspace::State::paint_drag_preview(DrawList& out) const {
    if (!drag_card) {
        return;
    }
    auto const& preview = *drag_card;
    if (!preview.destination.empty()) {
        auto fill = preview.color;
        fill.a = .21F;
        out.rectangle(preview.destination, fill, 6.F, preview.color);
    }
    if (preview.native) {
        return;
    }
    auto const      card_width = std::min(width, 244.F);
    constexpr float card_height = 54.F;
    float const     preview_height = preview.floating ? 142.F : card_height;
    Box const       card{.x = std::clamp(preview.point.x + 18.F, 0.F, std::max(0.F, width - card_width - 6.F)),
                         .y = std::clamp(preview.point.y + 18.F, 0.F, std::max(0.F, height - preview_height - 6.F)),
                         .width = card_width,
                         .height = card_height};
    if (preview.floating) {
        auto body = card;
        body.height = preview_height;
        auto fill = canvas;
        fill.a = .7F;
        out.rectangle(body, fill, 8.F, preview.color);
    }
    out.rectangle(card, header, 8.F, preview.color);
    float const inset = preview.asset ? 52.F : 12.F;
    if (preview.asset) {
        paint_asset_preview(out, {card.x + 5.F, card.y + 5.F, 42.F, 42.F}, preview.asset, Icon::Box, 21.F);
    }
    caption(out, {card.x + inset, card.y + 4.F, card.width - inset - 8.F, 23.F}, preview.title, text, true);
    caption(out, {card.x + inset, card.y + 27.F, card.width - inset - 8.F, 22.F}, preview.action, preview.color);
}

void Workspace::State::place_panel(DockPanel panel, std::optional<DockSide> side, std::optional<DockPanel> before) {
    auto next = layout;
    if (before) {
        move_dock_tab_before(next, panel, *before);
    }
    assign_panel(next, diagnostics_visible, panel, side);
    focus_viewport = false;
    apply_layout(next);
}

void Workspace::State::dock_drag(Item& item, DockPanel panel) {
    ui::bind_context(item, [this, panel](Box anchor) {
        open_menu("menu.dock.tab", anchor, {{.id = "dock.detach_pane", .label = L"Detach panel", .choose = [this, panel] {
                                                 send_panel({PanelAction::Detach, panel});
                                             }}});
    });
    auto const id = item.id;
    docking_drag.bind(
        item, [this, panel](Point position) { return dock_target(panel, position); }, [this] { request(false); },
        [this, panel](ui::Dock target, Point position) {
            std::optional<DockPanel> before;
            if (panel < DockPanel::OutputLog) {
                for (auto const other : {DockPanel::Outliner, DockPanel::Details, DockPanel::Content}) {
                    if (auto const* tab = tree.find(key("dock.pane", static_cast<unsigned>(other)));
                        tab && tab->bounds.contains(position) && other != panel) {
                        before = other;
                        break;
                    }
                }
            }
            place_panel(panel, dock_side(target), before);
        },
        [this, panel, id](Point position) {
            if (auto const* source = tree.find(id); source && !source->bounds.contains(position)) {
                send_panel({PanelAction::Detach, panel, window.screen_point(position)});
            }
        },
        [this, panel](std::optional<Point> point) { preview_tab_drag(point, pane_names[static_cast<unsigned>(panel)], panel); });
}

void Workspace::State::build_chrome(Item& root) {
    for (auto const [dock, side] : {std::pair{&regions_.left_dock, DockSide::Left}, std::pair{&regions_.right_dock, DockSide::Right}}) {
        auto const b = box(dock->tabs);
        if (b.width <= 0.0F || dock->count == 0U) {
            continue;
        }
        auto&      tabs = region(root, key("dock.tabs", static_cast<unsigned>(side)), Role::TabList, b, L"Dock tabs");
        auto const cell = (b.width - 8.0F) / static_cast<float>(dock->count);
        for (unsigned i = 0U; i < dock->count; ++i) {
            auto const pane = dock->panels[i];
            auto&      tab = button(
                tabs, key("dock.pane", static_cast<unsigned>(pane)),
                {.x = 4.0F + static_cast<float>(i) * cell, .y = 3.0F, .width = cell - 3.0F, .height = 25.0F},
                pane_names[static_cast<unsigned>(pane)],
                [this, side, pane] {
                    auto next = layout;
                    (side == DockSide::Left ? next.left_dock_tab : next.right_dock_tab) = pane;
                    apply_layout(next);
                },
                true, dock->active == pane, Role::Tab);
            style_button(tab, Icon::None, dock->count > 1U && dock->active == pane, false, true);
            dock_drag(tab, pane);
        }
        ui::bind_tabs(tabs, tree, key("dock.pane", static_cast<unsigned>(dock->active)));
    }
    splitter(root, box(regions_.left_dock.splitter), Splitter::LeftDock);
    splitter(root, box(regions_.right_dock.splitter), Splitter::RightDock);
    splitter(root, box(regions_.drawer_splitter), Splitter::Drawer);
    auto const tabs = box(regions_.drawer_tabs);
    if (tabs.width > 0.0F) {
        auto&      drawer = region(root, "drawer.tabs", Role::TabList, tabs, L"Drawer", header);
        auto const add_tab = [&](unsigned position, DockPanel panel, Action action, Icon icon, bool selected) {
            bool const floating = floating_panels.test(static_cast<unsigned>(panel));
            auto const cell = std::min(118.0F, std::max(1.0F, tabs.width - 16.0F) / 3.0F);
            auto&      tab = button(
                drawer, action_id(action),
                {.x = 8.0F + static_cast<float>(position) * cell, .y = 4.0F, .width = cell - 3.0F, .height = 27.0F},
                pane_names[static_cast<unsigned>(panel)],
                [this, action, panel, floating] {
                    if (floating) {
                        send_panel({PanelAction::Activate, panel});
                    } else {
                        send({.action = action});
                    }
                },
                true, selected && !floating, Role::Tab);
            style_button(tab, icon, selected && !floating, cell < 72.0F, true);
            if (!floating) {
                dock_drag(tab, panel);
            }
        };
        add_tab(0U, DockPanel::Content, Action::ShowAssets, Icon::Folder, layout.assets_visible);
        add_tab(1U, DockPanel::OutputLog, Action::ToggleOutputLog, Icon::Log, layout.output_log_visible);
        add_tab(2U, DockPanel::Diagnostics, Action::ToggleDiagnostics, Icon::Diagnostics, diagnostics_visible);
        auto const active = diagnostics_visible         ? Action::ToggleDiagnostics
                            : layout.output_log_visible ? Action::ToggleOutputLog
                                                        : Action::ShowAssets;
        ui::bind_tabs(drawer, tree, action_id(active));
    }
}

void Workspace::State::build_status(Item& root) {
    auto& footer =
        region(root, "workspace.status", Role::Group, {.x = 0.0F, .y = height - 27.0F, .width = width, .height = 27.0F}, L"Status", header);
    footer.on_paint = [](Item const& self, DrawList& out) {
        out.rectangle(self.bounds, header);
        out.rectangle({.x = 0.0F, .y = self.bounds.y, .width = self.bounds.width, .height = 1.0F}, border);
    };
    float const message_width = std::max(0.0F, width - (capture_pending ? 421.0F : 310.0F));
    label(footer, "status.message", {.x = 14.0F, .y = 0.0F, .width = message_width, .height = 27.0F}, status, muted);
    if (capture_pending) {
        button(footer, "status.capture.cancel", {14.F + message_width, 2.F, 104.F, 23.F}, L"Cancel export",
               [this] { send({.action = Action::CancelCapture}); });
    }
    label(footer, "status.save", {.x = width - 293.F, .y = 0.F, .width = 106.F, .height = 27.F},
          unsaved_actions ? std::format(L"Unsaved ({})", unsaved_actions) : L"Saved", unsaved_actions ? warning : muted);
    tooltips["status.save"] = unsaved_actions ? L"Project changes across all documents. Use Save All to publish them together."
                                              : L"All project changes are saved.";
    label(footer, "status.utilization", {.x = width - 183.0F, .y = 0.0F, .width = 176.0F, .height = 27.0F},
          std::format(L"GPU {}  \u00b7  CPU {}", percentage(system_load.gpu), percentage(system_load.cpu)), muted);
}

void Workspace::State::build_document_commands(Item& root) {
    auto const* tab = active_tab();
    add_window_caption(root, window, width, tab ? tab->title : L"TajsEngine");
    auto& toolbar =
        region(root, "workspace.document_commands", Role::Group, {0.F, window_caption_height, width, 36.F}, L"Project commands", header);
    bool const save_all = save_label() == L"Save All";
    style_button(command(toolbar, {7.F, 5.F, 75.F, 26.F}, save_all ? L"Save All" : L"Save", Action::Save),
                 save_all ? Icon::None : Icon::Save);
    style_button(command(toolbar, {85.F, 5.F, 29.F, 26.F}, L"Undo", Action::Undo), Icon::Undo, false, true, true);
    style_button(command(toolbar, {115.F, 5.F, 29.F, 26.F}, L"Redo", Action::Redo), Icon::Redo, false, true, true);
    command(toolbar, {369.F, 5.F, 123.F, 26.F}, L"Redock document", Action::RedockDocument);
    if (tab) {
        auto const title = tab->title + (tab->dirty ? L" *" : L"");
        auto&      handle = button(
            toolbar, key("document.tab", tab->view),
            {.x = 151.F, .y = 5.F, .width = std::max(0.F, std::min(212.F, width - 158.F)), .height = 26.F}, title, [] {}, true, true,
            Role::Tab);
        style_button(handle, Icon::None, true, false, true);
        bind_document_tab_drag(handle, *tab);
    }
}

void Workspace::State::open_menu(std::string id, Box anchor, std::vector<MenuItem> entries, bool searchable, bool viewport_owner) {
    popup_menu.open(std::move(id), anchor, std::move(entries), searchable,
                    viewport_owner ? std::function<void()>([this] { pending_viewport_focus = true; }) : std::function<void()>{});
}

void Workspace::State::close_menu() { popup_menu.close(); }

void Workspace::State::build_menu(Item& root) {
    popup_menu.build(root, {.width = width, .height = height}, [this](Item& row, MenuItem const& entry) {
        style_button(row, Icon::None, false, false, true);
        if (entry.thumbnail) {
            row.on_paint = [thumbnail = entry.thumbnail](Item const& self, DrawList& out) {
                auto const bounds = self.bounds;
                auto const side = bounds.height - 6.F;
                if (self.focused || self.hovered) {
                    surface(out, bounds, selected, self.focused);
                }
                thumbnail(out, {.x = bounds.x + 4.F, .y = bounds.y + 3.F, .width = side, .height = side});
                caption(out, {.x = bounds.x + side + 13.F, .y = bounds.y, .width = bounds.width - side - 18.F, .height = bounds.height},
                        self.label, self.enabled ? text : muted);
            };
            tooltips[row.id] = row.label;
        } else {
            if (row.label.find(L'\t') != std::wstring::npos) {
                row.on_paint = [](Item const& self, DrawList& out) {
                    auto const bounds = self.bounds;
                    if (self.hovered || self.focused) {
                        out.rectangle(bounds, selected, 7.F, self.focused ? accent : Color{.a = 0.F});
                    }
                    auto const label = std::wstring_view(self.label);
                    auto const separator = label.find(L'\t');
                    auto const title = label.substr(0, separator);
                    auto const hint = label.substr(separator + 1);
                    Box const  content{
                        .x = bounds.x + 10.F, .y = bounds.y, .width = std::max(0.F, bounds.width - 20.F), .height = bounds.height};
                    auto const      foreground = self.enabled ? text : ui::rgb(0x777f9d);
                    auto const      hint_width = std::ceil(TextLine(hint, content.height).width());
                    auto const      minimum_title = std::min(72.F, TextLine(title, content.height).width());
                    constexpr float gap = 16.F;
                    if (hint.empty() || content.width < minimum_title + gap + hint_width) {
                        caption(out, content, title, foreground);
                        return;
                    }
                    caption(out, {.x = content.x, .y = content.y, .width = content.width - hint_width - gap, .height = content.height},
                            title, foreground);
                    caption(out, {.x = content.right() - hint_width, .y = content.y, .width = hint_width, .height = content.height}, hint,
                            self.enabled ? muted : foreground);
                };
            }
            if (!entry.tooltip.empty()) {
                tooltips[row.id] = entry.tooltip;
            }
        }
    });
}

void Workspace::State::arrange_workspace() {
    if (!rebuild) {
        return;
    }
    TAJS_PROFILE_SCOPE_CATEGORY("UI layout and widgets", diagnostics::Category::Editor);
    auto const begin = std::chrono::steady_clock::now();
    rebuild = false;
    tooltips.clear();
    content_action_available = false;
    asset_drop_targets.clear();
    asset_drop_folders.clear();
    RECT const  client{.left = 0, .top = 0, .right = static_cast<LONG>(width), .bottom = static_cast<LONG>(height)};
    auto const* tab = active_tab();
    bool const  settings = tab && tab->document.kind == scene::DocumentKind::ProjectSettings;
    auto        visible = layout;
    if (settings) {
        visible.outliner_visible = visible.details_visible = false;
    }
    regions_ = visible_layout(client, visible, focus_viewport, diagnostics_visible, floating_panels);
    auto root = node("workspace", Role::Window, {.x = 0.0F, .y = 0.0F, .width = width, .height = height}, L"TajsEngine");
    root.on_paint = [](Item const& self, DrawList& out) { out.rectangle(self.bounds, canvas); };
    if (detached_panel) {
        regions_ = {};
        auto const redock_x = width - window_caption_buttons_width(window) - 139.F;
        auto&      title =
            add_window_caption(root, window, width, pane_names[static_cast<unsigned>(*detached_panel)], std::max(0.F, redock_x - 24.F));
        style_button(button(title, "dock.return_panel", {redock_x, 8.F, 131.F, 28.F}, L"Redock panel",
                            [this] { send_panel({PanelAction::Dock, *detached_panel}); }),
                     Icon::None);
        constexpr float top = window_caption_height + 4.F;
        Box const       area{3.F, top, width - 6.F, height - top - 30.F};
        switch (*detached_panel) {
            case DockPanel::Outliner:
                build_outliner(root, area);
                break;
            case DockPanel::Details:
                build_details(root, area);
                break;
            case DockPanel::Content:
                regions_.assets = {3, static_cast<LONG>(top), client.right - 3, client.bottom - 30};
                build_content(root, area);
                build_reference_results(root);
                break;
            case DockPanel::OutputLog:
                build_log(root, area);
                break;
            case DockPanel::Diagnostics:
                build_diagnostics_workspace(root, area);
                break;
        }
    } else if (detached_document && settings) {
        build_document_commands(root);
        constexpr float top = window_caption_height + 39.F;
        Box const       bounds{3.F, top, width - 6.F, height - top - 30.F};
        if (tab->project_settings && tab->project_settings_state->project_selected) {
            build_project_settings_document(root, bounds, *tab);
        } else if (preferences_view) {
            build_preferences(root, bounds);
        }
    } else if (detached_document && !active_document(scene::DocumentKind::Level)) {
        if (tab) {
            build_document_commands(root);
            constexpr float top = window_caption_height + 39.F;
            build_asset_document(root, {3.F, top, width - 6.F, height - top - 30.F}, *tab);
        }
    } else {
        build_header(root);
        if (settings) {
            auto const bounds = box(regions_.viewport_frame);
            if (tab->project_settings && tab->project_settings_state->project_selected) {
                build_project_settings_document(root, bounds, *tab);
            } else if (preferences_view) {
                build_preferences(root, bounds);
            }
        } else if (tab && tab->document.kind == scene::DocumentKind::Level) {
            build_viewport(root);
        } else if (tab) {
            build_asset_document(root, box(regions_.viewport_frame), *tab);
        } else {
            build_overview(root, box(regions_.viewport_frame));
        }
        if (auto const b = box(regions_.outliner); b.width > 0.F) {
            build_outliner(root, b);
        }
        if (auto const b = box(regions_.details); b.width > 0.F) {
            build_details(root, b);
        }
        if (auto const b = box(regions_.assets); b.width > 0.0F) {
            build_content(root, b);
        }
        if (auto const b = box(regions_.output_log); b.width > 0.0F) {
            build_log(root, b);
        }
        if (auto const b = box(regions_.diagnostics); b.width > 0.0F) {
            build_diagnostics_workspace(root, b);
        }
        build_chrome(root);
        build_reference_results(root);
    }
    build_status(root);
    build_modal(root);
    build_menu(root);
    auto const publish_help = [this](auto&& visit, Item& widget) -> void {
        if (widget.semantics.help.empty()) {
            if (auto const hint = tooltips.find(widget.id); hint != tooltips.end()) {
                widget.semantics.help = hint->second;
            }
        }
        for (auto const& child : widget.children) {
            visit(visit, *child);
        }
    };
    publish_help(publish_help, root);
    tree.replace(std::move(root));
    tree.arrange({.x = 0.0F, .y = 0.0F, .width = width, .height = height});
    ++profile.rebuilds;
    profile.rebuild_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    if (!pending_focus.empty()) {
        auto const id = std::exchange(pending_focus, {});
        tree.focus(id);
    }
    if (std::exchange(pending_viewport_focus, false) && !popup_menu.open() && !modal) {
        tree.focus({});
        window.focus_scene();
    }
}

Workspace::Workspace(platform::Window& window) : state_(std::make_unique<State>(window)) {}
Workspace::~Workspace() = default;

void Workspace::resize(float const w, float const h) {
    auto& s = *state_;
    if (w == s.width && h == s.height) {
        return;
    }
    s.width = w;
    s.height = h;
    s.request();
}

Rect Workspace::viewport_rect() {
    state_->arrange_workspace();
    return state_->active_document(scene::DocumentKind::Level) ? State::box(state_->regions_.viewport) : Rect{};
}

bool Workspace::viewport_interactive(Point point) {
    auto const v = viewport_rect();
    return viewport_input_allowed() && State::inside(v, point);
}

bool Workspace::viewport_input_allowed() const { return !state_->modal && !state_->popup_menu.open(); }

bool Workspace::content_interactive(Point point) {
    auto& s = *state_;
    s.arrange_workspace();
    return !s.modal && !s.popup_menu.open() && State::box(s.regions_.assets).contains(point);
}

std::optional<ui::Rect> Workspace::text_caret() const { return state_->controls.text_caret(); }

DrawList const& Workspace::draw_list() {
    TAJS_PROFILE_SCOPE_CATEGORY("UI draw list", diagnostics::Category::Editor);
    auto& s = *state_;
    s.arrange_workspace();
    if (s.repaint || (s.tree.dirty() & Dirty::Paint) != Dirty::None) {
        auto const begin = std::chrono::steady_clock::now();
        s.draws.clear();
        s.tree.draw(s.draws);
        s.paint_drag_preview(s.draws);
        if (auto const* hover = s.tree.hovered(); !s.drag_card && hover && s.tooltip_visible && hover->id == s.hovered_tooltip) {
            if (auto const tip = s.tooltips.find(hover->id); tip != s.tooltips.end()) {
                float const width =
                    std::max(18.0F, std::min(s.width - 8.0F, std::clamp(TextLine(tip->second, 27.0F).width() + 14.0F, 80.0F, 450.0F)));
                float const height =
                    std::min(std::max(1.0F, s.height - 8.0F), measure_text(tip->second, width - 14.0F, 13.0F).height + 12.0F);
                State::Box const b{.x = std::clamp(hover->bounds.x, 4.0F, std::max(4.0F, s.width - width - 4.0F)),
                                   .y = std::clamp(hover->bounds.bottom() + 4.0F, 4.0F, std::max(4.0F, s.height - height - 4.0F)),
                                   .width = width,
                                   .height = height};
                State::surface(s.draws, b, State::header, true);
                State::caption(s.draws, {.x = b.x + 7.0F, .y = b.y + 6.0F, .width = b.width - 14.0F, .height = b.height - 12.0F},
                               tip->second, State::text, false, TextOverflow::Wrap);
            }
        }
        s.tree.clear_dirty(Dirty::Paint);
        s.repaint = false;
        ++s.profile.draws;
        s.profile.draw_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }
    return s.draws;
}

Workspace::Profile Workspace::profile() const { return state_->profile; }

bool Workspace::consume_present_dirty() {
    auto&      s = *state_;
    bool const pending = std::exchange(s.present_dirty, false) || (s.tree.dirty() & Dirty::Present) != Dirty::None;
    s.tree.clear_dirty(Dirty::Present);
    return pending;
}

void Workspace::State::update_terrain_hover_modifiers(InputEvent const& event) {
    bool const changed = event.type == InputType::KeyUp || (event.type == InputType::KeyDown && !event.repeat);
    if (!changed || (event.key != VK_SHIFT && event.key != VK_CONTROL) || modal || popup_menu.open() || tree.captured()) {
        return;
    }
    auto* viewport = tree.hovered();
    if (viewport && viewport->id == "viewport.image" && viewport->on_input) {
        auto hover = event;
        hover.type = InputType::PointerMove;
        hover.position = tree.pointer_position();
        viewport->on_input(*viewport, hover);
    }
}

bool Workspace::input(InputEvent const& event) {
    auto& s = *state_;
    s.arrange_workspace();
    if (event.type == InputType::KeyDown && event.key == VK_ESCAPE && s.tree.captured()) {
        return s.tree.dispatch(event);
    }
    if (event.type == InputType::PointerDown && !s.popup_menu.open() && !s.modal) {
        s.graph_input_focus = State::GraphInputFocus::None;
        auto const* tab = s.active_tab();
        if (tab && tab->level_state) {
            auto const* hierarchy = s.tree.find("outliner.entities");
            auto const* preview = s.tree.find("asset_document.preview");
            if (hierarchy && hierarchy->bounds.contains(event.position)) {
                s.graph_input_focus = State::GraphInputFocus::Outliner;
            } else if ((preview && preview->bounds.contains(event.position)) || viewport_interactive(event.position)) {
                s.graph_input_focus = State::GraphInputFocus::Viewport;
            }
        }
    }
    if (event.type == InputType::PointerDown && (event.button == PointerButton::Back || event.button == PointerButton::Forward)) {
        if (s.tree.captured() || !content_interactive(event.position)) {
            return false;
        }
        if (s.content.navigate_history(event.button == PointerButton::Forward)) {
            s.request();
        }
        return true;
    }
    if (s.capture_keybind(event) || s.popup_menu.input(event)) {
        return true;
    }
    if (event.type == InputType::KeyDown && event.key == VK_ESCAPE && s.modal) {
        s.finish_modal(2U);
        return true;
    }
    s.update_terrain_hover_modifiers(event);
    auto const handled = s.tree.dispatch(event);
    if (!handled && !s.popup_menu.open() && !s.modal && event.type == InputType::KeyDown) {
        auto const* focused = s.tree.focused();
        auto const  id = focused ? std::string_view(focused->id) : std::string_view{};
        bool const  text = focused && focused->role == Role::TextField;
        bool const  composing_key = text && !event.control && !event.alt && (event.key < VK_F1 || event.key > VK_F24);
        bool const  outliner = id == "outliner.entities" || id.starts_with("outliner.entity.") || id.starts_with("outliner.disclosure.") ||
                               id.starts_with("outliner.visibility.") ||
                               (!focused && s.graph_input_focus == State::GraphInputFocus::Outliner);
        auto const  scope = text                         ? ShortcutScope::Workspace
                            : outliner                   ? ShortcutScope::Outliner
                            : id.starts_with("content.") ? ShortcutScope::Content
                            : id == "asset_document.preview" || (!focused && s.graph_input_focus == State::GraphInputFocus::Viewport)
                                ? ShortcutScope::Viewport
                                : ShortcutScope::Workspace;
        if (!composing_key) {
            if (auto const command = resolve_shortcut(event, scope, s.keybindings)) {
                if (!event.repeat) {
                    s.send({.action = *command});
                }
                return true;
            }
        }
    }
    return handled || s.modal.has_value() || s.popup_menu.open();
}

bool Workspace::input_captured() const { return state_->tree.captured() != nullptr; }

void Workspace::cancel_input() {
    state_->tree.cancel();
    state_->request();
}

Tree& Workspace::semantic_tree() {
    state_->arrange_workspace();
    return state_->tree;
}

void Workspace::poll() {
    if (state_->layout.output_log_visible) {
        state_->refresh_log();
    }
    auto&       s = *state_;
    auto const* hover = s.tree.hovered();
    if (hover == nullptr || !s.tooltips.contains(hover->id)) {
        if (!s.hovered_tooltip.empty()) {
            s.hovered_tooltip.clear();
            s.tooltip_visible = false;
            s.request(false);
        }
        return;
    }
    auto const now = std::chrono::steady_clock::now();
    if (hover->id != s.hovered_tooltip) {
        s.hovered_tooltip = hover->id;
        s.hover_time = now;
        s.tooltip_visible = false;
        s.request(false);
    } else if (!s.tooltip_visible && now - s.hover_time >= std::chrono::milliseconds(480)) {
        s.tooltip_visible = true;
        s.request(false);
    }
}

void Workspace::set_command_sink(WorkspaceCommandSink sink) { state_->command_sink = std::move(sink); }

void Workspace::set_terrain_input(std::function<ui::InputReply(ui::InputEvent const&, ui::Rect)> input) {
    state_->terrain_input = std::move(input);
}

void Workspace::command(Event event) {
    if (!state_->modal) {
        state_->send(std::move(event));
    }
}

bool Workspace::command_available(Action action, bool explicit_entity) const { return state_->command_available(action, explicit_entity); }

void Workspace::commit_pending_input() { state_->flush_edit(); }

void Workspace::close_active_document() {
    auto& s = *state_;
    if (auto const* tab = s.active_tab(); tab && !s.modal) {
        s.send_document({.action = DocumentAction::Close, .view = tab->view, .document = tab->document});
    }
}

void Workspace::set_document_tabs(std::vector<DocumentTab> tabs, ViewId active, bool detached) {
    auto& s = *state_;
    if (s.document_tabs == tabs && s.active_view == active && s.detached_document == detached) {
        return;
    }
    if (s.active_view != active) {
        s.commit_edit(false);
        s.tree.cancel();
        s.tree.focus({});
        s.close_menu();
    }
    s.document_tabs = std::move(tabs);
    s.active_view = active;
    if (auto const* tab = s.active_tab(); tab && tab->document.kind != scene::DocumentKind::ProjectSettings && !detached) {
        std::erase(s.recent_documents, tab->document);
        s.recent_documents.insert(s.recent_documents.begin(), tab->document);
        if (s.recent_documents.size() > 5U) {
            s.recent_documents.pop_back();
        }
        s.overview_scroll = 0.F;
    }
    s.detached_document = detached;
    s.update_title();
    s.request();
}

void Workspace::focus_document_tab(ViewId view) {
    state_->pending_focus = State::key("document.tab", view);
    state_->request();
}

void Workspace::focus_panel_tab(DockPanel panel) {
    auto& s = *state_;
    if (s.detached_panel == panel) {
        s.pending_focus = "dock.return_panel";
        s.request();
        return;
    }
    switch (panel) {
        case DockPanel::Outliner:
        case DockPanel::Details:
            s.pending_focus = State::key("dock.pane", static_cast<unsigned>(panel));
            break;
        case DockPanel::Content:
            s.pending_focus = s.layout.content_dock == DockSide::Bottom ? action_id(Action::ShowAssets)
                                                                        : State::key("dock.pane", static_cast<unsigned>(panel));
            break;
        case DockPanel::OutputLog:
            s.pending_focus = action_id(Action::ToggleOutputLog);
            break;
        case DockPanel::Diagnostics:
            s.pending_focus = action_id(Action::ToggleDiagnostics);
            break;
    }
    s.request();
}

void Workspace::set_view(std::wstring scene_name, std::wstring project_name, bool const dirty, TransformTool tool, bool const can_undo,
                         bool const can_redo, renderer::FrameOptions frame, EditorPreferences const& preferences, bool const project_open) {
    auto&      s = *state_;
    bool const update_title = s.scene_name != scene_name || s.dirty != dirty;
    if (frame.output != s.frame.output) {
        s.gpu_timing.clear();
        s.sample_progress.clear();
        s.fallback.clear();
    }
    s.scene_name = std::move(scene_name);
    s.project_name = std::move(project_name);
    s.dirty = dirty;
    s.transform_tool = tool;
    s.can_undo = can_undo;
    s.can_redo = can_redo;
    s.frame = frame;
    s.gpu_timings = preferences.gpu_timings;
    if (s.distance_unit != preferences.distance_unit) {
        if (auto const* focused = s.tree.focused(); focused && s.tree.find(focused->id + ".unit")) {
            s.tree.cancel();
            s.flush_edit();
        }
        s.distance_unit = preferences.distance_unit;
    }
    s.project_open = project_open;
    s.keybindings = preferences.keybindings;
    if (!s.gpu_timings) {
        s.gpu_timing.clear();
    }
    if (update_title) {
        s.update_title();
    }
    s.request();
}

void Workspace::set_transform_options(bool const local, bool const snap) {
    state_->local = local;
    state_->snap = snap;
    state_->request();
}

void Workspace::set_status(std::wstring value) {
    auto& s = *state_;
    if (s.status == value) {
        return;
    }
    s.status = std::move(value);
    if (auto* readout = s.tree.find("status.message")) {
        readout->label = s.status;
    }
    s.request(false);
}

void Workspace::set_capture_pending(bool pending) {
    if (state_->capture_pending != pending) {
        state_->capture_pending = pending;
        state_->request();
    }
}

void Workspace::set_pipeline_status(std::wstring detail, bool failed) {
    auto& s = *state_;
    if (s.pipeline_status != detail || s.pipeline_failed != failed) {
        s.pipeline_status = std::move(detail);
        s.pipeline_failed = failed;
        s.request();
    }
}

void Workspace::set_unsaved_actions(std::size_t count) {
    if (state_->unsaved_actions != count) {
        state_->unsaved_actions = count;
        state_->request();
    }
}

void Workspace::set_system_load(platform::SystemLoad value) {
    auto& s = *state_;
    if (s.system_load == value) {
        return;
    }
    s.system_load = value;
    if (auto* readout = s.tree.find("status.utilization")) {
        readout->label = std::format(L"GPU {}  \u00b7  CPU {}", percentage(value.gpu), percentage(value.cpu));
    }
    s.request(false);
}

void Workspace::set_presentation_rate(double fps) {
    auto& s = *state_;
    auto  rate = s.diagnostics_view && !s.diagnostics_view->settings.show_hud ? std::wstring{}
                 : fps > 0.0                                                  ? std::format(L"Host CPU {:.0f}/s", fps)
                                                                              : L"Host CPU —";
    if (rate != s.timing) {
        s.timing = std::move(rate);
        if (auto* readout = s.tree.find("viewport.timing")) {
            readout->label = s.timing;
        }
        s.request(false);
    }
}

void Workspace::set_completed_frame(std::shared_ptr<renderer::CompletedRenderFrame const> completed) {
    auto& s = *state_;
    if (s.completed_frame == completed) {
        return;
    }
    s.completed_frame = std::move(completed);
    std::wstring gpu_timing = L"Scene GPU —";
    std::wstring sample_progress;
    std::wstring fallback;
    if (s.completed_frame) {
        auto const& timings = s.completed_frame->timings;
        auto const& plan = s.completed_frame->plan;
        if (plan.available() && plan.path_transport) {
            sample_progress = std::format(L"{} spp", s.completed_frame->path_samples_total);
        }
        if (plan.available() && s.gpu_timings) {
            if (auto const ms = std::accumulate(timings.milliseconds.begin(), timings.milliseconds.end(), 0.0); ms > 0.0) {
                gpu_timing = std::format(L"Scene GPU {:.2f} ms", ms);
            }
        }
        for (auto const& choice : {plan.output_producer, plan.primary, plan.visibility, plan.occlusion, plan.reflections, plan.diffuse}) {
            if (choice.fallback != renderer::FrameFallback::None) {
                fallback = renderer::fallback_label(choice.fallback);
                break;
            }
        }
    }
    if (gpu_timing != s.gpu_timing || sample_progress != s.sample_progress || fallback != s.fallback) {
        s.gpu_timing = std::move(gpu_timing);
        s.sample_progress = std::move(sample_progress);
        s.fallback = std::move(fallback);
        if (auto* readout = s.tree.find("viewport.gpu_timing")) {
            readout->label = s.gpu_timing;
        }
        if (auto* readout = s.tree.find("viewport.samples")) {
            readout->label = s.sample_progress;
        }
        if (auto* readout = s.tree.find("viewport.fallback")) {
            readout->label = s.fallback;
        }
        s.request(false);
    }
}

void Workspace::bind_diagnostics(std::shared_ptr<DiagnosticsView> view) {
    state_->diagnostics_view = std::move(view);
    state_->request();
}

void Workspace::refresh_diagnostics() {
    auto& s = *state_;
    if (s.diagnostics_view && s.diagnostics_revision != s.diagnostics_view->revision) {
        s.diagnostics_revision = s.diagnostics_view->revision;
        bool const hud_changed = s.diagnostics_hud != s.diagnostics_view->settings.show_hud;
        s.diagnostics_hud = s.diagnostics_view->settings.show_hud;
        if (diagnostics_visible() || hud_changed) {
            s.request();
        }
    }
}

bool Workspace::diagnostics_visible() const {
    auto const& s = *state_;
    return s.detached_panel == DockPanel::Diagnostics ||
           (!s.focus_viewport && s.diagnostics_visible && !s.floating_panels.test(static_cast<unsigned>(DockPanel::Diagnostics)) &&
            (!s.active_tab() || s.active_tab()->document.kind != scene::DocumentKind::ProjectSettings));
}

void Workspace::bind_panel(DockPanel panel) {
    state_->detached_panel = panel;
    state_->update_title();
    state_->request();
}

void Workspace::set_floating_panels(std::bitset<5> panels) {
    if (state_->floating_panels != panels) {
        state_->floating_panels = panels;
        state_->request();
    }
}

void Workspace::finish_window_drag(core::Point screen) {
    auto& s = *state_;
    if (s.detached_panel) {
        s.send_panel({PanelAction::Dock, *s.detached_panel, screen});
    } else if (auto const* tab = s.active_tab()) {
        s.send_document({DocumentAction::Dock, tab->view, tab->document, screen});
    }
}

void Workspace::close_panel() {
    if (state_->detached_panel && !state_->modal) {
        state_->send_panel({PanelAction::Close, *state_->detached_panel});
    }
}

void Workspace::hide_panel(DockPanel panel) {
    auto& s = *state_;
    auto  next = s.layout;
    switch (panel) {
        case DockPanel::Outliner:
            next.outliner_visible = false;
            break;
        case DockPanel::Details:
            next.details_visible = false;
            break;
        case DockPanel::Content:
            next.assets_visible = false;
            break;
        case DockPanel::OutputLog:
            next.output_log_visible = false;
            break;
        case DockPanel::Diagnostics:
            s.diagnostics_visible = false;
            break;
    }
    s.apply_layout(next);
}

bool Workspace::dock_panel(DockPanel panel, core::Point screen) {
    auto&      s = *state_;
    auto const point = s.window.client_point(screen);
    if (!point || s.modal || s.popup_menu.open()) {
        return false;
    }
    s.arrange_workspace();
    auto const dock = s.dock_target(panel, *point);
    if (!dock) {
        return false;
    }
    s.place_panel(panel, dock_side(*dock));
    return true;
}

bool Workspace::document_drop_target(core::Point screen) const {
    auto const& s = *state_;
    auto const  point = s.window.client_point(screen);
    return point && !s.modal && !s.popup_menu.open() && point->y >= WorkspaceLayout::toolbar_height && point->y < WorkspaceLayout::dock_top;
}

std::optional<core::Rect> Workspace::window_dock_preview(core::Point screen, std::optional<DockPanel> panel) {
    auto&      s = *state_;
    auto const point = s.window.client_point(screen);
    if (!point || s.modal || s.popup_menu.open()) {
        return std::nullopt;
    }
    s.arrange_workspace();
    Rect bounds{};
    if (panel) {
        if (auto const side = s.dock_target(*panel, *point)) {
            bounds = s.dock_preview_bounds(*panel, *side);
        }
    } else if (document_drop_target(screen)) {
        if (auto const* tabs = s.tree.find("workspace.documents")) {
            bounds = tabs->bounds;
        }
    }
    if (!bounds.empty()) {
        auto const first = s.window.screen_point({bounds.x, bounds.y});
        auto const last = s.window.screen_point({bounds.right(), bounds.bottom()});
        if (first && last) {
            return Rect{first->x, first->y, last->x - first->x, last->y - first->y};
        }
    }
    return std::nullopt;
}

void Workspace::set_tab_drag_preview(std::function<bool(std::optional<core::Point>, std::wstring_view, std::wstring_view, bool)> preview,
                                     std::function<bool(core::Point)> document_target) {
    state_->tab_drag_preview = std::move(preview);
    state_->document_dock_target = std::move(document_target);
}

std::wstring Workspace::drag_title() const {
    if (auto const panel = state_->detached_panel) {
        return pane_names[static_cast<unsigned>(*panel)];
    }
    auto const* tab = state_->active_tab();
    return tab ? tab->title : L"";
}

void Workspace::transfer_panel_state(DockPanel panel, Workspace const& source) {
    if (panel == DockPanel::Content) {
        state_->content = source.state_->content;
    } else if (panel == DockPanel::Details) {
        state_->copied_component = source.state_->copied_component;
        state_->copied_values = source.state_->copied_values;
    } else if (panel == DockPanel::OutputLog) {
        state_->log_y = source.state_->log_y;
        state_->log_selected = source.state_->log_selected;
    }
    state_->request();
}

void Workspace::show_inspector() {
    auto& s = *state_;
    auto  next = s.layout;
    show_dock(next, DockPanel::Details);
    s.focus_viewport = false;
    s.level_view().details_y = 0.0F;
    s.apply_layout(next);
}

void Workspace::rename_selection() {
    auto& s = *state_;
    if (!s.object || !s.command_available(Action::RenameObject)) {
        return;
    }
    reveal_selection();
    show_inspector();
    s.pending_focus.clear();
    s.arrange_workspace();
    if (s.tree.focus("details.field.0")) {
        static_cast<void>(s.tree.dispatch({.type = InputType::KeyDown, .key = 'A', .control = true}));
    }
}

void Workspace::show_asset_browser(bool const visible) {
    auto& s = *state_;
    auto  next = s.layout;
    if (visible) {
        show_dock(next, DockPanel::Content);
        if (next.content_dock == DockSide::Bottom) {
            s.diagnostics_visible = false;
        }
    } else {
        next.assets_visible = false;
    }
    s.focus_viewport = false;
    s.apply_layout(next);
}

void Workspace::toggle_asset_browser() { show_asset_browser(state_->focus_viewport || !state_->layout.assets_visible); }

void Workspace::toggle_output_log() {
    auto& s = *state_;
    auto  next = s.layout;
    next.output_log_visible = s.focus_viewport || !next.output_log_visible;
    if (next.output_log_visible && next.content_dock == DockSide::Bottom) {
        next.assets_visible = false;
    }
    s.diagnostics_visible = false;
    s.focus_viewport = false;
    s.apply_layout(next);
}

void Workspace::toggle_diagnostics() {
    auto& s = *state_;
    auto  next = s.layout;
    s.diagnostics_visible = s.focus_viewport || !s.diagnostics_visible;
    if (s.diagnostics_visible) {
        next.output_log_visible = false;
        if (next.content_dock == DockSide::Bottom) {
            next.assets_visible = false;
        }
    }
    s.focus_viewport = false;
    s.apply_layout(next);
}

void Workspace::toggle_viewport_focus() {
    state_->focus_viewport = !state_->focus_viewport;
    state_->request();
}

void Workspace::search_outliner() {
    auto& s = *state_;
    auto  next = s.layout;
    show_dock(next, DockPanel::Outliner);
    s.focus_viewport = false;
    s.apply_layout(next);
    s.arrange_workspace();
    s.tree.focus("outliner.search");
}

void Workspace::restore_layout(WorkspacePreferences preferences) {
    state_->focus_viewport = false;
    state_->diagnostics_visible = false;
    state_->apply_layout(preferences, false);
}
WorkspacePreferences const& Workspace::layout_preferences() const { return state_->layout; }

void Workspace::show_capture_menu(bool exporting) {
    auto&       s = *state_;
    auto const* anchor = s.tree.find(action_id(Action::CaptureMenu));
    if (!anchor) {
        return;
    }
    std::vector<State::MenuItem> items{
        {.id = "viewport.capture.snapshot",
         .label = command_menu_label(Action::Capture, s.keybindings),
         .choose = [&s] { s.send({.action = Action::Capture}); }},
        {.id = "viewport.capture.converged",
         .label = command_menu_label(Action::CaptureConverged, s.keybindings),
         .choose = [&s] { s.send({.action = Action::CaptureConverged}); },
         .enabled = !exporting},
    };
    if (exporting) {
        items.push_back({.id = "viewport.capture.cancel", .label = L"Cancel Converged Export", .choose = [&s] {
                             s.send({.action = Action::CancelCapture});
                         }});
    }
    s.open_menu("menu.viewport.capture", anchor->bounds, std::move(items), false, true);
}

void Workspace::show_open_menu() {
    auto&      s = *state_;
    auto const entry = [&s](Action action, std::wstring name = {}) {
        if (name.empty()) {
            name = command_menu_label(action, s.keybindings);
        }
        return State::MenuItem{.id = action_id(action) + ".menu",
                               .label = std::move(name),
                               .choose = [&s, action] { s.send({.action = action}); },
                               .enabled = s.command_available(action)};
    };
    auto const                   save = s.save_label();
    std::vector<State::MenuItem> items{entry(Action::OpenFile), entry(Action::ImportAssets), entry(Action::NewLevel),
                                       entry(Action::Save, save)};
    if (save != L"Save All") {
        items.push_back(entry(Action::SaveAll));
    }
    items.insert(items.end(),
                 {entry(Action::SaveAs), entry(Action::Undo), entry(Action::Redo), entry(Action::AddMenu, L"Add entity\u2026"),
                  entry(Action::ProjectLevels, L"Project scenes\u2026"), entry(Action::ProjectSettings), entry(Action::NewLevelViewport),
                  entry(Action::DetachDocument), entry(Action::RedockDocument), entry(Action::UiGallery)});
    s.open_menu("menu.file", {.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F}, std::move(items));
}

void Workspace::show_add_menu() {
    auto& s = *state_;
    auto  anchor = Rect{.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F};
    if (auto const* add = s.tree.find("title.add")) {
        anchor = add->bounds;
    } else if (auto const* asset_add = s.tree.find("asset_document.add")) {
        anchor = asset_add->bounds;
    } else if (auto const* outliner = s.tree.find("outliner.more")) {
        anchor = outliner->bounds;
    }
    s.open_menu("menu.add", anchor, s.entity_creation_items());
}

std::vector<Workspace::State::MenuItem> Workspace::State::entity_creation_items(scene::EntityId const parent) {
    std::vector<MenuItem> items, primitives;
    items.reserve(scene::entity_template_descriptors.size() + 1U);
    primitives.reserve(assets::primitive_descriptors.size());
    for (auto const& descriptor : scene::entity_template_descriptors) {
        MenuItem item{.id = "create.entity." + std::string(descriptor.key),
                      .label = wide(descriptor.label),
                      .choose = [this, parent, key = descriptor.key] {
                          auto& view = level_view();
                          graph_input_focus = GraphInputFocus::Outliner;
                          view.expand_objects = true;
                          view.collapsed_entities.erase(parent);
                          send_asset({.action = AssetAction::CreateEntity, .property = std::string(key), .entity = parent});
                      }};
        (descriptor.primitive ? primitives : items).push_back(std::move(item));
    }
    items.insert(items.begin() + 1, {.id = "create.primitives", .label = L"Primitives", .children = std::move(primitives)});
    if (!parent) {
        items.push_back({.id = "add.import_mesh",
                         .label = L"Import model\u2026",
                         .choose = [this] { send_asset({.action = AssetAction::Import, .kind = assets::AssetKind::StaticMesh}); },
                         .enabled = !assets_busy});
    }
    return items;
}

void Workspace::show_view_picker() {
    auto&                        s = *state_;
    std::vector<State::MenuItem> items;
    unsigned                     shortcut = 1U;
    for (auto value : renderer::viewport_outputs) {
        auto const  index = static_cast<int>(value);
        auto const& info = view_catalog::hint(value);
        items.push_back({.id = State::key("output", index),
                         .label = (s.frame.output == value ? L"✓ " : L"") + std::wstring(renderer::outputs[index].name),
                         .choose = [&s, index] { s.send({.action = Action::SetOutput, .index = index}); },
                         .enabled = true,
                         .keywords = info.keywords,
                         .tooltip = info.legend,
                         .shortcut = shortcut <= 9U ? shortcut : 0U});
        ++shortcut;
    }
    auto const  viewport = viewport_rect();
    auto const* picker = s.tree.find(action_id(Action::ViewModeMenu));
    s.open_menu("menu.viewport", picker ? picker->bounds : viewport, std::move(items), true, true);
    s.arrange_workspace();
    s.tree.focus("menu.search");
}

void Workspace::show_project_levels(bool const from_tabs) {
    auto&                        s = *state_;
    std::vector<State::MenuItem> items;
    for (auto const& entry : s.content.levels()) {
        auto const id = entry.metadata.id;
        auto const document = scene::DocumentKey{.kind = scene::DocumentKind::Level, .id = id};
        auto const tab = std::ranges::find(s.document_tabs, document, &DocumentTab::document);
        auto       title = wide(entry.metadata.name);
        if (tab != s.document_tabs.end() && tab->dirty) {
            title += L" *";
        }
        if (id == s.content.startup()) {
            title += L" (startup)";
        }
        if (tab != s.document_tabs.end() && tab->view == s.active_view) {
            title += L" \u2713";
        }
        items.push_back({.id = "menu.level." + assets::asset_id_string(id), .label = std::move(title), .choose = [&s, id] {
                             s.open_document(scene::DocumentKind::Level, id);
                         }});
    }
    if (items.empty()) {
        items.push_back({.id = "menu.levels.empty", .label = L"No Levels in this project", .choose = {}, .enabled = false});
    }
    auto const* browse = from_tabs ? s.tree.find("document.browse_levels") : nullptr;
    s.open_menu("menu.levels", browse ? browse->bounds : State::Box{.x = 171.F, .y = 8.F, .width = 72.F, .height = 28.F}, std::move(items),
                true);
}

void Workspace::show_parent_menu(scene::EntityWorld const& document, int const selection) {
    auto& s = *state_;
    if (selection < 0 || static_cast<std::size_t>(selection) >= document.size()) {
        return;
    }
    auto const entity = document.entities()[static_cast<std::size_t>(selection)];
    if (!s.structure_editable(entity)) {
        return;
    }
    auto const hierarchy = scene_outliner(document);
    auto const row = std::ranges::find(hierarchy, static_cast<std::size_t>(selection), &OutlinerEntry::object);
    if (row == hierarchy.end()) {
        return;
    }
    auto const subtree_end = std::find_if(row + 1, hierarchy.end(), [&](auto const& entry) { return entry.depth <= row->depth; });
    std::vector<State::MenuItem> menu{{.id = "parent.root",
                                       .label = s.active_document(scene::DocumentKind::Level) ? L"Level root" : L"Composition root",
                                       .choose = [&s, entity] { s.send({.action = Action::SetParent, .entity = entity}); }}};
    for (auto it = hierarchy.begin(); it != hierarchy.end(); ++it) {
        if (it >= row && it < subtree_end) {
            continue;
        }
        auto const id = document.entities()[it->object];
        if (!s.parent_allowed(entity, id)) {
            continue;
        }
        auto const& name = document.get<scene::NameComponent>(id).value;
        auto        label = std::wstring(std::min(it->depth, 8U) * 2U, L' ') + wide(name);
        menu.push_back({.id = State::key("parent.entity", id), .label = std::move(label), .choose = [&s, entity, parent = id] {
                            s.send({.action = Action::SetParent, .entity = entity, .target_entity = parent});
                        }});
    }
    auto const* outliner = s.tree.find("dock.outliner");
    auto const  b = outliner ? outliner->bounds : State::box(s.regions_.outliner);
    s.open_menu("menu.parent", {.x = b.x + 12.0F, .y = b.y + b.height - 34.0F, .width = 92.0F, .height = 29.0F}, std::move(menu));
}
} // namespace tajs::editor
