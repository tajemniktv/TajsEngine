#include "editor/workspace_internal.h"
#include "engine/graphics/diagnostics/options.h"
#include "editor/window_chrome.h"
#include "engine/ui/controls/interactions.h"
#include "engine/ui/controls/inspection.h"
#include "editor/editor_shortcuts.h"

#include "editor/scene_tools.h"
#include "engine/assets/derived_data.h"
#include "engine/core/units.h"
#include "engine/core/log.h"
#include "engine/platform/clipboard.h"
#include "engine/scene/authoring.h"
#include "engine/scene/components.h"
#include "editor/view_catalog.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>
#include <memory>
#include <utility>

namespace tajs::editor {
using namespace ui;

namespace {
constexpr std::array pane_names{L"Outliner", L"Details", L"Content", L"Output Log", L"Diagnostics"};
constexpr auto       viewport_overlay = ui::rgb(0x181829, .88F);
constexpr float      history_toolbar_width = 540.0F;
constexpr float      compact_title_width = 980.0F;
constexpr int        detached_dock_top = static_cast<int>(window_caption_height) + 4;

std::wstring percentage(int value) { return value < 0 ? L"\u2014" : std::format(L"{}%", value); }

std::string action_id(Action action) { return std::format("command.{}", static_cast<unsigned>(action)); }

bool can_restore(scene::HistoryPreview const& preview) { return preview.action && preview.conflict.empty(); }

std::wstring affected_documents(scene::HistoryPreview const& preview) {
    auto       result = wide(preview.conflict);
    auto const append = [&](std::wstring const& line) {
        if (!result.empty()) {
            result += L"\n";
        }
        result += line;
    };
    if (!preview.detail.empty()) {
        append(wide(preview.detail));
    }
    for (auto const& name : preview.documents) {
        append(wide(name));
    }
    if (preview.documents.size() < preview.document_count) {
        append(std::format(L"See all {} documents in Project history.", preview.document_count));
    }
    return result;
}

Event reviewed_action(Action action, HistoryScope scope, std::uint64_t id) {
    if (action == Action::UndoProject || action == Action::RedoProject) {
        scope.target.reset();
    }
    return {.action = action, .history_action = id, .history_scope = scope};
}

std::string history_identity(Event const& event) {
    auto const& scope = event.history_scope;
    return std::format("{}.{}.{}.{}", action_id(event.action), scope.generation,
                       scope.target ? assets::asset_id_string(scope.target->id) : "project", event.history_action);
}

std::string panel_tab_id(DockPanel panel) {
    switch (panel) {
        case DockPanel::Content:
            return action_id(Action::ShowAssets);
        case DockPanel::OutputLog:
            return action_id(Action::ToggleOutputLog);
        case DockPanel::Diagnostics:
            return action_id(Action::ToggleDiagnostics);
        case DockPanel::Outliner:
        case DockPanel::Details:
            return std::format("dock.pane.{}", static_cast<unsigned>(panel));
    }
    return {};
}

DockSide dock_side(ui::Dock side) {
    return side == ui::Dock::Left ? DockSide::Left : side == ui::Dock::Right ? DockSide::Right : DockSide::Bottom;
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

void Workspace::State::caption(DrawList& out, Box b, std::wstring_view const value, StyleRef const& style, Color color,
                               TextOverflow overflow) {
    if (b.width > 0.0F && b.height > 0.0F && !value.empty() && style) {
        out.push_clip(b);
        out.text(b, value, style, color, overflow);
        out.pop_clip();
    }
}

void Workspace::State::draw_icon(DrawList& out, Box b, Icon icon, Color color, float const size) {
    if (icon == Icon::None) {
        return;
    }
    out.symbol(b, static_cast<wchar_t>(icon), size, color);
}

void Workspace::State::style_button(Item& item, Icon icon, bool active, bool icon_only, bool quiet, bool dropdown) {
    auto const [left, trailing] = ui::style_button(item, *ui_style,
                                                   {.active = active,
                                                    .quiet = quiet,
                                                    .icon_only = icon_only,
                                                    .icon = static_cast<wchar_t>(icon),
                                                    .disclosure = dropdown ? static_cast<wchar_t>(Icon::ChevronDown) : L'\0'});
    if (!item.label.empty() && (icon_only || TextLine(item.label, item.placement.height, ui_style->role(TextRole::Control)).width() >
                                                 item.placement.width - left - trailing)) {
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
    return label_role(parent, std::move(id), b, std::move(value), heading ? TextRole::Heading : TextRole::Control, color, overflow);
}

Workspace::State::Item& Workspace::State::label_role(Item& parent, std::string id, Box b, std::wstring value, TextRole role, Color color,
                                                     TextOverflow overflow) {
    auto       item = node(std::move(id), Role::Label, b, std::move(value));
    auto const style = ui_style->role(role);
    item.text_style = style;
    item.on_paint = [style, color, overflow](Item const& self, DrawList& out) {
        caption(out, self.bounds, self.label, style, color, overflow);
    };
    return parent.add(std::move(item));
}

void Workspace::State::refresh_ui_style(bool force) {
    auto const gen = ui::font_catalog_generation();
    auto const sys = ui::system_text_scale();
    if (!force && ui_style && style_generation == gen && style_system_scale == sys) {
        return;
    }
    ui_style = ui::make_shared_ui_style(editor_theme, typography_profile, sys);
    style_generation = gen;
    style_system_scale = sys;
    controls.set_style(ui_style);
    request(true);
}

WorkspaceChromeMetrics Workspace::State::chrome_metrics() const noexcept {
    auto const&            st = *ui_style;
    WorkspaceChromeMetrics m;
    m.title_height = static_cast<int>(std::lround(st.caption_height(window_caption_height)));
    m.document_tabs_height = std::max(WorkspaceLayout::document_tabs_height, static_cast<int>(std::ceil(st.control_height())) + 14);
    m.dock_tabs_height = std::max(WorkspaceLayout::dock_tabs_height, static_cast<int>(std::ceil(st.control_height())) + 4);
    m.drawer_tab_height = std::max(WorkspaceLayout::drawer_tab_height, static_cast<int>(std::ceil(st.control_height())) + 7);
    m.status_height = std::max(WorkspaceLayout::status_height, static_cast<int>(std::ceil(st.line_height(TextRole::Control))) + 8);
    m.gap = std::max(5, static_cast<int>(std::lround(st.section_gap() - 1.F)));
    return m;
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
    : window(target), ui_style(ui::make_shared_ui_style(editor_theme, typography_profile)), style_generation(ui::font_catalog_generation()),
      style_system_scale(ui::system_text_scale()),
      controls(tree, ui_style, [this](bool layout_changed) { request(layout_changed); },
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
    auto const linked = scene_instance_context.find(entity);
    return linked == scene_instance_context.end() || linked->second.instance == entity;
}

bool Workspace::State::parent_allowed(scene::EntityId const entity, scene::EntityId const parent) const {
    auto const context = scene_instance_context.find(parent);
    if (!structure_editable(entity) ||
        (parent && !source_edit_name.empty() && (context == scene_instance_context.end() || !context->second.source_member))) {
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
    bool const  level = tab && tab->document.kind == scene::DocumentKind::Scene;
    if (live_world()) {
        switch (action) {
            case Action::ToggleSimulation:
            case Action::ViewModeMenu:
            case Action::SetOutput:
            case Action::FrameSelection:
            case Action::Bookmark:
            case Action::RestoreCamera:
            case Action::ResetCamera:
                return level && !simulation.expired();
            case Action::Open:
            case Action::Close:
            case Action::PlayScene:
            case Action::NewSceneViewport:
            case Action::DetachDocument:
            case Action::RedockDocument:
            case Action::ShowOutliner:
            case Action::ShowAssets:
            case Action::Inspector:
            case Action::ProjectSettings:
            case Action::Preferences:
            case Action::ToggleDiagnostics:
            case Action::ToggleOutputLog:
            case Action::ToggleViewportFocus:
            case Action::SaveWorkspaceLayout:
            case Action::RetryViewportPipelines:
                break;
            default:
                return false;
        }
    }
    bool const graph = tab && tab->scene_state;
    bool const selected = graph && (explicit_entity || object.has_value());
    bool const structural = selected && (explicit_entity || structure_editable(object->id));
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
        case Action::CompareRenderers:
            return level && !live_world();
        case Action::PlayScene:
        case Action::PlaySceneWalking:
        case Action::PlaySceneWithoutPlayer:
            return level && simulation.expired() && (!capture_pending || !play.expired());
        case Action::SaveAs:
        case Action::NewSceneViewport:
        case Action::ViewModeMenu:
        case Action::SetOutput:
        case Action::Capture:
        case Action::CaptureMenu:
        case Action::CaptureConverged:
        case Action::ToggleSimulation:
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
            return selected;
        case Action::ToggleObjectVisibility:
            return selected;
        case Action::ShowAllObjects:
            return graph;
        case Action::SelectObject:
        case Action::AddMenu:
        case Action::Inspector:
        case Action::SearchOutliner:
        case Action::ShowOutliner:
            return graph;
        case Action::ProjectSettings:
        case Action::ProjectScenes:
            return project_open;
        case Action::Save:
            return active_tab() != nullptr;
        case Action::SaveAll:
            return project_open || active_document(scene::DocumentKind::Scene) || unsaved_actions > 0;
        case Action::Undo:
            return can_restore(undo);
        case Action::Redo:
            return can_restore(redo);
        default:
            return true;
    }
}

std::vector<ui::MenuItem> Workspace::State::preview_items() {
    auto const& preview = *scene_view().editor_world();
    auto        choose = [this](PreviewCommand command) {
        return [this, command] { send_asset({.action = AssetAction::ControlPreview, .preview = command}); };
    };
    using enum PreviewCommand;
    return {{.id = "preview.freeze",
             .label = preview.frozen() ? L"Resume previews" : L"Freeze previews",
             .choose = choose(preview.frozen() ? Resume : Freeze)},
            {.id = "preview.sky",
             .label = preview.sky_playing() ? L"Pause sky and wind" : L"Play sky and wind",
             .choose = choose(preview.sky_playing() ? PauseSky : PlaySky),
             .enabled = preview.clock() != nullptr,
             .tooltip = preview.clock() ? L"" : L"Enable the sky clock in the active Environment."},
            {.id = "preview.particles",
             .label = preview.particles_playing() ? L"Pause particles" : L"Play particles",
             .choose = choose(preview.particles_playing() ? PauseParticles : PlayParticles),
             .enabled = preview.has_particles(),
             .tooltip = preview.has_particles() ? L"" : L"Add a Particle Emitter to the Scene."},
            {.id = "preview.reset",
             .label = L"Reset previews",
             .choose = choose(Reset),
             .tooltip = L"Restore authored poses, sky time and initial particle state."}};
}

void Workspace::State::send(Event event) {
    if (event.action == Action::DeleteObject || event.action == Action::DuplicateObject) {
        auto const& document = *scene_view().document;
        auto const  ids = document.selection().items();
        if (ids.size() > 1 && document.selection().contains(event.entity ? event.entity : document.primary())) {
            if (!source_edit_name.empty() || !std::ranges::all_of(ids, [this](auto id) { return structure_editable(id); })) {
                return;
            }
            if (event.entities.empty()) {
                event.entities.assign(ids.begin(), ids.end());
            }
        }
    }
    // Pending Edit text can become the next history entry. A live World
    // must not queue history commands that could execute after Stop.
    if ((!history_command(event.action) || live_world()) && !command_available(event.action, event.entity != 0)) {
        return;
    }
    if (event.action == Action::PlayScene || event.action == Action::ToggleSimulation) {
        event.stop_live_world = live_world();
    }
    switch (event.action) {
        // Opening the project menu traps focus. Publish pending text first
        // so Save and the displayed history describe that same edit.
        case Action::Open:
        case Action::SaveAs:
        case Action::Save:
        case Action::SaveAll:
        case Action::DetachDocument:
        case Action::RedockDocument:
        case Action::NewSceneViewport:
        case Action::PlayScene:
        case Action::PlaySceneWalking:
        case Action::PlaySceneWithoutPlayer:
        case Action::ToggleSimulation:
        case Action::Close:
        case Action::NewScene:
        case Action::OpenFile:
        case Action::ImportAssets:
        case Action::ProjectHistory:
        case Action::CompareRenderers:
        case Action::UndoProject:
        case Action::RedoProject:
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

bool Workspace::State::tab_dirty(DocumentTab const& tab) const {
    return tab.dirty || (tab.document.kind == scene::DocumentKind::ProjectSettings && preferences_view &&
                         Workspace::preferences_dirty(*preferences_view));
}

assets::AssetId Workspace::State::active_document(scene::DocumentKind kind) const {
    auto const* tab = active_tab();
    return tab && tab->document.kind == kind ? tab->document.id : assets::AssetId{};
}

SceneDocumentViewState& Workspace::State::scene_view() {
    auto const* tab = active_tab();
    return tab && tab->scene_state ? *tab->scene_state : empty_scene_view;
}

void Workspace::State::update_title() const {
    if (detached_panel) {
        window.title(pane_names[static_cast<unsigned>(*detached_panel)]);
        return;
    }
    auto const* tab = active_tab();
    window.title(tab ? tab->title + (tab_dirty(*tab) ? L" * - TajsEngine" : L" - TajsEngine") : L"TajsEngine");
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
    if (active_document(scene::DocumentKind::Scene)) {
        return L"Save Scene";
    }
    if (active_document(scene::DocumentKind::Asset)) {
        return L"Save Asset";
    }
    return active_document(scene::DocumentKind::ProjectSettings) ? L"Save Project Settings" : L"Save";
}

void Workspace::State::build_header(Item& root) {
    auto const  chrome = chrome_metrics();
    float const cap_h = static_cast<float>(chrome.title_height);
    float const ctrl_h = ui_style->control_height();
    float const ctrl_y = std::max(0.F, (cap_h - ctrl_h) * .5F);
    auto&       title = add_window_caption(root, window, width, L"TajsEngine", *ui_style, 149.F);
    for (auto const& child : title.children) {
        if (child->role == Role::Button) {
            tooltips[child->id] = child->label;
        }
    }
    if (width >= history_toolbar_width) {
        auto const history_button = [&](float x, Action action, Icon icon, scene::HistoryPreview const& preview) {
            auto const request = reviewed_action(action, history_scope, preview.action);
            auto&      item = button(
                title, action_id(action), {x, ctrl_y, 32.F, ctrl_h}, std::wstring(command_descriptor(action)->label),
                [this, request] { send(request); }, command_available(action));
            item.target_id = history_identity(request);
            style_button(item, icon, false, true, true);
            auto hint = shortcut_hint(action, item.label);
            if (preview.action) {
                hint += L" · " + wide(preview.label) + L"\n" + affected_documents(preview);
            }
            tooltips[item.id] = std::move(hint);
        };
        history_button(171.F, Action::Undo, Icon::Undo, undo);
        history_button(206.F, Action::Redo, Icon::Redo, redo);
    }
    bool const  compact = width < compact_title_width;
    float const focus_width = compact ? 46.F : 105.F;
    float const settings_x = width - window_caption_buttons_width(window) - 36.F;
    float const controls = settings_x - focus_width - 6.F;
    auto const  name_width = TextLine(project_name, cap_h, ui_style->role(TextRole::Control)).width() + 4.0F;
    float const label_x = std::max(width >= history_toolbar_width ? 248.F : 171.F, (width - name_width) / 2.0F);
    if (controls > label_x + 70.0F) {
        label(title, "title.project", {.x = label_x, .y = 0.0F, .width = controls - label_x - 8.0F, .height = cap_h}, project_name, muted);
    }
    style_button(command(title, {.x = controls, .y = ctrl_y, .width = focus_width, .height = ctrl_h}, L"Focus view",
                         Action::ToggleViewportFocus, true, focus_viewport),
                 Icon::Focus, focus_viewport, compact);
    style_button(button(title, "title.preferences", {.x = settings_x, .y = ctrl_y, .width = 30.0F, .height = ctrl_h}, L"Settings",
                        [this] { send({.action = Action::Preferences}); }),
                 Icon::Settings, active_tab() && active_tab()->document.kind == scene::DocumentKind::ProjectSettings, true, true);
    build_document_tabs(root);
}

void Workspace::State::build_document_tabs(Item& root) {
    auto const  chrome = chrome_metrics();
    float const tab_strip_y = static_cast<float>(chrome.title_height) + 4.F;
    float const tab_strip_h = std::max(31.F, static_cast<float>(chrome.document_tabs_height) - 11.F);
    float const tab_btn_h = std::max(27.F, tab_strip_h - 4.F);
    auto&       tabs = region(root, "workspace.documents", Role::TabList,
                              {.x = 7.F, .y = tab_strip_y, .width = width - 14.F, .height = tab_strip_h}, L"Documents", header);
    tabs.clip_children = true;
    constexpr float margin = 4.F, min_tab = 108.F, max_tab = 176.F, close_width = 24.F;
    constexpr float action_width = 32.F;
    auto const      available = std::max(0.F, width - 14.F - 2.F * margin);
    auto const      selected = std::ranges::find(document_tabs, active_view, &DocumentTab::view);
    auto const      index =
        selected != document_tabs.end() ? std::optional(static_cast<std::size_t>(selected - document_tabs.begin())) : std::nullopt;
    auto const strip = ui::layout_tab_strip(document_tabs.size(), index, available, min_tab, max_tab, action_width);
    auto const tab_width = std::max(strip.width, close_width + margin);
    float      x = margin;
    for (auto i = strip.visible.begin; i < strip.visible.end; ++i) {
        auto const& tab = document_tabs[i];
        auto const  active = tab.view == active_view;
        auto const  title = tab.title + (tab_dirty(tab) ? L" *" : L"");
        auto&       handle = button(
            tabs, key("document.tab", tab.view), {.x = x, .y = 2.F, .width = tab_width - close_width - margin, .height = tab_btn_h}, title,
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
                            {.x = x + tab_width - close_width - margin, .y = 2.F, .width = close_width, .height = tab_btn_h},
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
                                                     .label = tab.title + (tab_dirty(tab) ? L" *" : L""),
                                                     .choose = [this, view = tab.view, document = tab.document] {
                                                         send_document({DocumentAction::Activate, view, document});
                                                     }});
                                }
                                open_menu("menu.documents", anchor->bounds, std::move(items), true);
                            }),
                     Icon::More, false, true, true);
    }
    ui::bind_tabs(tabs, tree, index ? key("document.tab", active_view) : std::string{});
}

void Workspace::State::build_terrain_toolbar(Item& root, SceneDocumentViewState& level, Box area) {
    constexpr std::array modes{L"Raise", L"Lower", L"Smooth", L"Flatten", L"Cut", L"Fill", L"Slope", L"Paint", L"Foliage"};
    float const          width = area.width - 12.F;
    bool const           flatten = level.terrain_brush.mode == assets::TerrainBrushMode::Flatten;
    bool const           cutout =
        level.terrain_brush.mode == assets::TerrainBrushMode::Cut || level.terrain_brush.mode == assets::TerrainBrushMode::Fill;
    bool const  painting = level.terrain_brush.mode == assets::TerrainBrushMode::Paint;
    bool const  foliage = level.terrain_brush.mode == assets::TerrainBrushMode::Foliage;
    auto const  max_columns = std::clamp(static_cast<std::size_t>((width - 6.F) / 67.F), std::size_t{1}, modes.size());
    auto const  rows = (modes.size() + max_columns - 1U) / max_columns;
    auto const  columns = (modes.size() + rows - 1U) / rows;
    float const modes_top = cutout ? 4.F : 35.F;
    float const field_top = modes_top + 25.F * static_cast<float>(rows) + 4.F;
    bool const  stacked = width < 220.F;
    float const secondary_top = field_top + (stacked ? 36.F : 0.F);
    float const channel_top = secondary_top + 40.F;
    float const paint_top = channel_top + (stacked ? 77.F : 28.F);
    float const content = painting ? paint_top + 39.F : flatten ? secondary_top + 76.F : (cutout ? field_top : secondary_top) + 40.F;
    float const height = std::min(content, area.height);
    auto& panel = region(root, "viewport.terrain", Role::Group, {area.x, area.bottom() - height, area.width, height}, L"Terrain tools",
                         viewport_overlay);
    panel.block_input = true;
    auto& terrain = scroll(panel, "viewport.terrain.tools", {0.F, 0.F, width, height}, L"Brush settings", level.terrain_tools_y, content);
    if (foliage) {
        auto const* mesh = native_assets().find(level.foliage_mesh);
        auto&       picker = button(terrain, "viewport.terrain.foliage_mesh", {.x = 3.F, .y = 3.F, .width = width - 6.F, .height = 29.F},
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
        auto&       picker = button(terrain, "viewport.terrain.brush_mask", {.x = 3.F, .y = 3.F, .width = width - 6.F, .height = 29.F},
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
                                                  assets::decoded_texture(texture->image->bytes(), 1024U));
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
             .y = modes_top + 25.F * static_cast<float>(index / columns),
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
            tooltips[mode_button.id] = L"Drag to place foliage in this Scene. Control-drag removes it.";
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
    float const field_width = stacked ? width - 6.F : (width - 12.F) * .5F;
    float const secondary_x = stacked ? 3.F : 9.F + field_width;
    field("radius", L"Radius", &assets::TerrainBrush::radius_m, {.x = 3.F, .y = field_top, .width = field_width});
    if (painting) {
        field("paint_strength", L"Paint weight", &assets::TerrainBrush::paint_strength,
              {.x = secondary_x, .y = secondary_top, .width = field_width});
    } else if (foliage) {
        Box const box{.x = secondary_x, .y = secondary_top, .width = field_width, .height = 13.F};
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
              {.x = secondary_x, .y = secondary_top, .width = field_width});
    }
    if (painting) {
        constexpr std::array channels{assets::TerrainPaintChannel::Material, assets::TerrainPaintChannel::Tint,
                                      assets::TerrainPaintChannel::Roughness};
        constexpr std::array titles{L"Material", L"Tint", L"Roughness"};
        float const          third = (width - 12.F) / 3.F;
        for (unsigned index = 0; index < channels.size(); ++index) {
            auto const key = "viewport.terrain.paint_channel." + std::to_string(index);
            auto&      control = button(
                terrain, key,
                {.x = stacked ? 3.F : 3.F + index * (third + 3.F),
                 .y = channel_top + (stacked ? index * 25.F : 0.F),
                 .width = stacked ? width - 6.F : third,
                 .height = 24.F},
                titles[index],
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
                    terrain, key, {.x = 3.F + layer * width * .5F, .y = paint_top, .width = (width - 12.F) * .5F, .height = 24.F},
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
                label(terrain, key + ".label", {.x = 3.F + c * (third + 3.F), .y = paint_top, .width = third, .height = 13.F}, names[c]);
                edit_field(terrain, key, {.x = 3.F + c * (third + 3.F), .y = paint_top + 14.F, .width = third, .height = 21.F}, names[c],
                           number(level.terrain_brush.paint_tint[c]), [this, &level, c](std::wstring next) {
                               auto const value = scene::parse_finite_number(utf8(next));
                               if (value < 0.F || value > 1.F)
                                   throw std::invalid_argument("Tint must be between zero and one.");
                               level.terrain_brush.paint_tint[c] = value;
                               request();
                           });
            }
        } else {
            label(terrain, "viewport.terrain.roughness.label", {.x = 3.F, .y = paint_top, .width = width - 6.F, .height = 13.F},
                  L"Roughness offset");
            edit_field(terrain, "viewport.terrain.roughness", {.x = 3.F, .y = paint_top + 14.F, .width = width - 6.F, .height = 21.F},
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
        field("height", L"Flatten height", &assets::TerrainBrush::target_height_m,
              {.x = 3.F, .y = secondary_top + 36.F, .width = field_width});
        tooltips["viewport.terrain.height"] = L"Control-click the terrain to sample its height.";
    }
    for (auto& child : terrain.children) {
        child->placement.y -= level.terrain_tools_y;
    }
    scrollbar(panel, "viewport.terrain.scroll", {width, 0.F, 10.F, height}, level.terrain_tools_y, content);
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
    style_button(button(list, "overview.new", {0.F, y, cell, 30.F}, L"New Scene", [this] { send({.action = Action::NewScene}); }),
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
                     key.kind == scene::DocumentKind::Scene ? Icon::Globe : Icon::Box, false, false, true);
        y += 31.F;
    };
    bool first = true;
    for (auto const key : recent_documents) {
        std::wstring name;
        if (key.kind == scene::DocumentKind::Scene) {
            auto const found = std::ranges::find_if(content.scenes(), [&](auto const& item) { return item.metadata.id == key.id; });
            if (found == content.scenes().end()) {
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
    heading("overview.levels", L"Project Scenes");
    for (auto const& item : content.scenes()) {
        auto const id = item.metadata.id;
        entry("overview.level." + assets::asset_id_string(id), {scene::DocumentKind::Scene, id},
              wide(item.metadata.name) + (id == content.startup() ? L"  ·  Startup" : L""));
    }
    if (content.scenes().empty()) {
        label(list, "overview.empty", {0.F, y, w, 26.F}, L"No Scenes yet", muted);
        y += 30.F;
    }
    controls.layout_scroll_content(list, overview_scroll, y + inset);
    scrollbar(panel, "overview.scroll", {area.width - 12.F, 0.F, 10.F, area.height}, overview_scroll, y + inset);
}

void Workspace::State::show_navigation_settings() {
    auto const* anchor = tree.find("viewport.navigation.settings");
    if (!anchor) {
        return;
    }
    auto const settings = navigation_settings.value_or(scene::NavigationSettings{.bounds = {{-10, -5, -10}, {10, 10, 10}}});
    auto const edit = [this](std::string key, std::wstring name, std::wstring value) {
        return MenuItem{.id = "navigation.setting." + key, .label = name + L"…", .choose = [this, key, name, value] {
                            ask_asset_text(name, value, [this, key](std::wstring next) {
                                send_asset({.action = AssetAction::SetNavigation, .property = key, .value = std::move(next)});
                            });
                        }};
    };
    auto const& [min, max] = settings.bounds;
    open_menu("menu.navigation.settings", anchor->bounds,
              {edit("x", L"X bounds (min and max, m)", std::format(L"{} {}", min.x, max.x)),
               edit("y", L"Y bounds (min and max, m)", std::format(L"{} {}", min.y, max.y)),
               edit("z", L"Z bounds (min and max, m)", std::format(L"{} {}", min.z, max.z)),
               {.id = "navigation.setting.selection",
                .label = L"Use selection as bounds",
                .choose = [this] { send_asset({.action = AssetAction::SetNavigation, .property = "selection"}); },
                .enabled = selection >= 0},
               edit("cell", L"Cell size (m)", number(settings.cell_m)),
               edit("height", L"Agent height (m)", number(settings.agent_height_m)),
               edit("radius", L"Agent radius (m)", number(settings.agent_radius_m)),
               edit("step", L"Step height (m)", number(settings.step_m)),
               edit("slope", L"Maximum slope (degrees)", number(settings.slope_degrees))},
              false, true);
}

void Workspace::State::show_navigation_exclusions() {
    auto const* anchor = tree.find("viewport.navigation.exclusions");
    if (!anchor || !navigation_settings) {
        return;
    }
    std::vector<MenuItem> items{{.id = "navigation.exclusion.add",
                                 .label = L"Exclude selected bounds",
                                 .choose = [this] { send_asset({.action = AssetAction::ExcludeNavigationSelection}); },
                                 .enabled = selection >= 0,
                                 .tooltip = L"Add a fixed volume from the selected object's world bounds."}};
    for (std::size_t i = 0; i < navigation_settings->exclusions.size(); ++i) {
        auto const& [min, max] = navigation_settings->exclusions[i];
        auto const id = "navigation.exclusion." + std::to_string(i);
        items.push_back({.id = id,
                         .label = std::format(L"Volume {} · ({:.2f}, {:.2f}, {:.2f})", i + 1U, min.x, min.y, min.z),
                         .children = {{.id = id + ".replace",
                                       .label = L"Use selected bounds",
                                       .choose = [this, i] { send_asset({.action = AssetAction::MoveNavigationExclusion, .entity = i}); },
                                       .enabled = selection >= 0},
                                      {.id = id + ".edit",
                                       .label = L"Edit bounds…",
                                       .choose =
                                           [this, i, min, max] {
                                               ask_asset_text(L"Exclusion bounds (lower XYZ, upper XYZ in m)",
                                                              std::format(L"{} {} {}  {} {} {}", min.x, min.y, min.z, max.x, max.y, max.z),
                                                              [this, i](std::wstring value) {
                                                                  send_asset({.action = AssetAction::MoveNavigationExclusion,
                                                                              .value = std::move(value),
                                                                              .entity = i});
                                                              });
                                           }},
                                      {.id = id + ".remove", .label = L"Remove volume", .choose = [this, i] {
                                           send_asset({.action = AssetAction::RemoveNavigationExclusion, .entity = i});
                                       }}}});
    }
    open_menu("menu.navigation.exclusions", anchor->bounds, std::move(items), false, true);
}

void PathInspector::complete(std::shared_ptr<renderer::CompletedRenderFrame const> const& frame) {
    if (pending && frame && frame->frame_id && pending->frame_id == frame->frame_id && frame->plan.requested.output == output) {
        pinned = frame;
        pending.reset();
    }
}

void Workspace::State::build_viewport(Item& root) {
    auto const v = box(regions_.viewport);
    if (v.width <= 0.0F || v.height <= 0.0F) {
        return;
    }

    region(root, "viewport.frame", Role::Panel, box(regions_.viewport_frame), L"Viewport");
    auto const* tab = active_tab();
    auto const  level = tab ? tab->scene_state : nullptr;
    bool const  path = renderer::frame_uses_path_transport(frame);
    bool const  inspect = path && level && play.expired() && simulation.expired();
    if (level && (!inspect || level->path_inspector.output != frame.output))
        level->path_inspector = {};
    if (!play.expired()) {
        build_play_view(root, v);
        return;
    }
    bool const simulating = !simulation.expired();
    bool const sculpt = !simulating && level && level->terrain_sculpt;
    auto       image = node("viewport.image", Role::Image, v, L"Live scene viewport");
    if (level) {
        image.on_input = [this, sculpt, level](Item& item, InputEvent const& event) {
            if (sculpt && event.type == InputType::PointerDown && event.button == PointerButton::Left) {
                flush_edit();
            }
            auto const reply = viewport_input ? viewport_input(event, item.bounds) : InputReply::Ignored;
            if (event.type == InputType::PointerDown && (event.control || level->path_inspector.pending) && reply == InputReply::Handled) {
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
    bool const      nav = !simulating && level && level->navigation_tools;
    // Keep the mode switch and scrollable palette reachable in short detached views.
    bool const  compact_palette = (sculpt || nav) && v.height < 270.F;
    bool const  hud = diagnostics_hud && !compact_palette;
    bool const  show_frame = hud && !timing.empty();
    bool const  show_gpu = hud && diagnostics_gpu && gpu_timings && !gpu_timing.empty();
    float const performance_height = show_frame && show_gpu ? 43.F : show_frame || show_gpu ? 26.F : 0.F;
    float const left = v.x + inset;
    float const top_row = v.y + inset;
    float const right = v.right() - inset;
    float const available = right - left;
    if (available < 148.0F || v.height < 2.0F * band + 2.0F * inset) {
        return;
    }
    float const middle = v.x + v.width * .5F;
    bool const  transforming = !simulating && !sculpt && transform_tool != TransformTool::Select;
    bool const  stacked_tools = transforming && available < 302.0F;
    float const tools_width = transforming && !stacked_tools ? 302.0F : 171.0F;
    float const tools_height = stacked_tools ? 2.0F * band : band;
    bool const  tools_on_top = available >= 156.0F + gap + tools_width;
    float const output_width = std::min(214.0F, tools_on_top ? available - gap - tools_width : available);
    bool const  performance_on_top = performance_height > 0.F && available >= output_width + tools_width + performance_width + 2.0F * gap;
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

    if (!compact_palette) {
        auto& output_group = group("viewport.output", {.x = left, .y = top_row, .width = output_width, .height = band}, L"Viewport output");
        std::wstring output = renderer::outputs[static_cast<unsigned>(frame.output)].name;
        if (auto const comparison = frame.comparison_for(frame.output); comparison.active()) {
            static constexpr std::array filters{L"", L" Mean", L" Var", L" 4x"};
            static constexpr std::array corrections{L"", L" XY", L" Tilt", L" XY+Tilt", L" Fixed"};
            static constexpr std::array relief{L"", L" P", L" R", L" R+S", L" RC"};
            static_assert(corrections.size() == renderer::hemisphere_names.size());
            static_assert(relief.size() == renderer::relief_names.size());
            output = std::format(L"{}{}{}{}", frame.output == renderer::Output::Lighting ? L"Lit" : L"Spec",
                                 filters.at(static_cast<unsigned>(comparison.filter)),
                                 corrections.at(static_cast<unsigned>(comparison.hemisphere)),
                                 relief.at(static_cast<unsigned>(comparison.relief)));
        }
        auto& output_button = command(output_group, {.x = 3.0F, .y = 3.0F, .width = output_width - 6.0F, .height = band - 6.0F},
                                      std::wstring(L"Output: ") + output, Action::ViewModeMenu);
        output_button.value = output;
        tooltips[output_button.id] =
            shortcut_hint(Action::ViewModeMenu, L"Choose viewport output. " + std::wstring(view_catalog::hint(frame.output).legend));
        output_button.on_paint = [style = ui_style->role(TextRole::Control)](Item const& self, DrawList& out) {
            auto const b = self.bounds;
            if (self.hovered || self.focused) {
                surface(out, b, selected, self.focused);
            }
            draw_icon(out, {.x = b.x + 4.0F, .y = b.y, .width = 22.0F, .height = b.height}, Icon::Image);
            draw_icon(out, {.x = b.right() - 24.0F, .y = b.y, .width = 21.0F, .height = b.height}, Icon::ChevronDown, muted, 13.0F);
            Box const   title{.x = b.x + 30.0F, .y = b.y, .width = b.width - 56.0F, .height = b.height};
            auto const& display = TextLine(self.label, b.height, style).width() <= title.width ? self.label : self.value;
            caption(out, title, display, style);
        };
    }
    if (!simulating && !compact_palette) {
        auto& tools =
            group("viewport.toolbar", {.x = tools_left, .y = tools_top, .width = tools_width, .height = tools_height}, L"Transform tools");
        icon_button(tools, {.x = 3.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::SelectTool, Icon::Select, L"Select",
                    L"Select tool", true, transform_tool == TransformTool::Select);
        icon_button(tools, {.x = 36.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::MoveTool, Icon::Move, L"Move", L"Move tool",
                    true, transform_tool == TransformTool::Move);
        icon_button(tools, {.x = 69.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::RotateTool, Icon::Reset, L"Rotate",
                    L"Rotate tool", true, transform_tool == TransformTool::Rotate);
        icon_button(tools, {.x = 102.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::ScaleTool, Icon::Frame, L"Scale",
                    L"Scale tool", true, transform_tool == TransformTool::Scale);
        icon_button(tools, {.x = 135.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::CombinedTool, Icon::Hierarchy,
                    L"Combined transform", L"Combined transform. Drag lines to move, rings to rotate, or endpoint handles to scale.", true,
                    transform_tool == TransformTool::Combined);
        if (transforming) {
            float const x = stacked_tools ? 3.0F : 171.0F;
            float const y = stacked_tools ? band + 3.0F : 3.0F;
            auto&       space = command(tools, {.x = x, .y = y, .width = 74.0F, .height = 29.0F}, local ? L"Local" : L"World",
                                        Action::ToggleTransformSpace);
            style_button(space, Icon::Globe, false, false, true);
            tooltips[space.id] = shortcut_hint(Action::ToggleTransformSpace, L"Switch between local and world transform axes");
            auto& snapping =
                command(tools, {.x = x + 77.0F, .y = y, .width = 51.0F, .height = 29.0F}, L"Snap", Action::ToggleTransformSnap, true, snap);
            style_button(snapping, Icon::None, snap, false, true);
            snapping.value = snap ? L"On" : L"Off";
            tooltips[snapping.id] = shortcut_hint(Action::ToggleTransformSnap, L"Snap in 0.25 m, 15°, and 10% steps");
        }
    }
    bool const  side_brush = sculpt && available >= 802.F;
    float const footer_space = available - (side_brush ? 370.F + gap : 0.F);
    float const axis_inset = footer_space >= 455.F ? 86.F : 0.F;
    float const footer_left = left + axis_inset;
    float const footer_width = footer_space - axis_inset;
    float const play_width = footer_width >= 210.F ? 33.F : 0.F;
    float const simulation_width = footer_width >= 290.F ? 82.F : 0.F;
    float const playback_width = play_width + simulation_width;
    float const controls_width = std::min(footer_width, 196.F + playback_width);
    bool const  stack_camera = footer_width < controls_width + gap + 148.F;
    bool const  hide_camera = compact_palette && stack_camera;
    if (sculpt) {
        auto const  bottom = v.bottom() - inset - (pipeline_status.empty() ? 0.F : band + gap) -
                             (side_brush ? 0.F : (stack_camera && !hide_camera ? 2.F : 1.F) * (band + gap));
        float const height = std::min(std::max(0.F, bottom - top_row), std::max(80.F, v.height * .45F));
        if (height >= 28.F) {
            build_terrain_toolbar(root, *level, {side_brush ? right - 370.F : left, bottom - height, std::min(370.F, available), height});
        }
    }

    if (performance_height > 0.F) {
        auto& performance =
            region(root, "viewport.metrics", Role::Group,
                   {.x = right - performance_width, .y = performance_top, .width = performance_width, .height = performance_height},
                   L"Viewport performance", viewport_overlay);
        if (show_frame) {
            label(performance, "viewport.timing", {10.F, 0.F, performance_width - 18.F, show_gpu ? 24.F : performance_height}, timing, live,
                  true);
            tooltips["viewport.timing"] = L"Smoothed time between scene frames, excluding UI-only and generated frames.";
        }
        if (show_gpu) {
            label(performance, "viewport.gpu_timing",
                  {10.F, show_frame ? 22.F : 0.F, performance_width - 18.F, show_frame ? 18.F : performance_height}, gpu_timing);
        }
    }

    bool const  performance_below_toolbar = performance_height > 0.F && !performance_on_top;
    bool const  stack_fallback = performance_below_toolbar && available < performance_width + gap + 154.0F;
    float const fallback_top = stack_fallback ? performance_top + performance_height + gap : tools_top + tools_height + gap;
    float const fallback_space = available - (performance_below_toolbar && !stack_fallback ? performance_width + gap : 0.0F);
    float const fallback_width = std::min(510.0F, fallback_space);
    if (!pipeline_status.empty()) {
        float const width = std::min(430.F, available);
        auto&       pipeline = group("viewport.pipeline", {.x = left, .y = v.bottom() - band - inset, .width = width, .height = band},
                                     L"Viewport pipeline preparation");
        auto const  message = pipeline_failed       ? L"Viewport pipeline failed"
                              : pipeline_validation ? L"GPU validation · Preparing pipelines may take minutes"
                                                    : L"Preparing viewport pipelines…";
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
    float      next_warning = fallback_top;
    auto const warning_style = ui_style->role(TextRole::Control);
    for (std::size_t i = 0; i < fallback.size(); ++i) {
        auto const& message = fallback[i];
        float const height =
            std::ceil(measure_text(message, std::max(1.F, fallback_width - 18.F), warning_style, TextOverflow::Wrap).height) + 12.F;
        auto& chip = label(root, i == 0 ? "viewport.fallback" : key("viewport.fallback", i), {left, next_warning, fallback_width, height},
                           message, warning);
        chip.on_paint = [warning_style](Item const& self, DrawList& out) {
            auto const b = self.bounds;
            surface(out, b, viewport_overlay, true);
            caption(out, {b.x + 9.F, b.y + 6.F, b.width - 18.F, b.height - 12.F}, self.label, warning_style, warning, TextOverflow::Wrap);
        };
        next_warning += height + gap;
    }
    if (!simulating && !source_edit_name.empty() && available >= 250.F) {
        float const width = std::min(390.F, available);
        auto& context = group("viewport.source_edit", {.x = left, .y = next_warning, .width = width, .height = band}, L"Source editing");
        label(context, "viewport.source_edit.name", {.x = 9.F, .y = 0.F, .width = width - 63.F, .height = band},
              L"Editing source · " + source_edit_name, accent);
        button(context, "viewport.source_edit.exit", {.x = width - 55.F, .y = 4.F, .width = 48.F, .height = 27.F}, L"Exit",
               [this] { send_asset({.action = AssetAction::ExitSourceContext}); });
        tooltips["viewport.source_edit.name"] = L"Edits and Save target the source Scene. Linked instances pick up the changes.";
    }

    float const action_width = inspect ? 158.F : 0.F;
    float const sample_width = std::min(available, 278.F + action_width);

    auto const bottom_row = v.bottom() - inset - band - (pipeline_status.empty() ? 0.F : band + gap);
    if (simulating) {
        auto& controls = group("viewport.footer", {footer_left, bottom_row, std::min(footer_width, 314.F), band}, L"Simulation");
        auto& stop =
            button(controls, "viewport.simulate", {3.F, 3.F, 62.F, 29.F}, L"Stop", [this] { send({.action = Action::ToggleSimulation}); });
        style_button(stop, Icon::None, true);
        tooltips[stop.id] = L"Stop simulation and return to Edit.";
        icon_button(controls, {68.F, 3.F, 33.F, 29.F}, Action::FrameSelection, Icon::Frame, L"Frame selection", L"Frame selection");
        label(controls, "viewport.simulation", {105.F, 0.F, 205.F, band}, footer_width >= 314.F ? L"Simulate · Editor camera" : L"Simulate",
              live);
        return;
    }
    auto& bottom = group("viewport.footer", {footer_left, bottom_row, controls_width, band}, L"Viewport actions");
    icon_button(bottom, {.x = 3.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::CaptureMenu, Icon::Camera, L"Capture",
                L"Save a snapshot, export a converged PNG or compare renderers");
    icon_button(bottom, {.x = 36.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::FrameSelection, Icon::Frame, L"Frame selection",
                L"Frame selection", selection >= 0);
    if (play_width > 0.F) {
        icon_button(bottom, {69.F, 3.F, play_width, 29.F}, Action::PlayScene, Icon::Play, L"Play Scene",
                    L"Play in this viewport. F1 controls, F8 detach camera, Esc stop.");
    }
    if (simulation_width > 0.F) {
        auto& start = button(bottom, "viewport.simulate", {69.F + play_width, 3.F, simulation_width, 29.F}, L"Simulate",
                             [this] { send({.action = Action::ToggleSimulation}); });
        style_button(start, Icon::None, false, false, true);
        tooltips[start.id] = L"Run physics and animation in this viewport.";
    }
    auto& mode = button(bottom, "viewport.mode", {70.F + playback_width, 3.F, controls_width - 73.F - playback_width, 29.F},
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
                                if (viewport_input) {
                                    viewport_input({.type = InputType::PointerLeave}, {});
                                }
                                request();
                            };
                            open_menu("menu.viewport.mode", anchor->bounds,
                                      {{.id = "mode.select", .label = L"Select", .choose = [choose] { choose(false, false); }},
                                       {.id = "mode.terrain",
                                        .label = L"Terrain",
                                        .choose = [choose] { choose(true, false); },
                                        .tooltip = L"Point at terrain to sculpt or paint. Escape cancels a stroke."},
                                       {.id = "mode.navigation",
                                        .label = L"Navigation",
                                        .choose = [choose] { choose(false, true); },
                                        .enabled = !level->source_edit},
                                       {.id = "viewport.walk",
                                        .label = L"Collision Walk",
                                        .choose = [this] { send({.action = Action::ToggleWalking}); },
                                        .tooltip = L"Walk on collision surfaces with WASD. Escape stops."},
                                       {.id = "mode.previews",
                                        .label = L"Scene previews",
                                        .tooltip = L"Preview time is shared across Scene views.",
                                        .children = preview_items()}},
                                      false, true);
                        });
    style_button(mode, Icon::None, false, false, true, true);
    tooltips[mode.id] = L"Choose viewport tools and Scene previews";
    float const camera_width = stack_camera ? std::min(240.F, footer_width) : std::min(240.F, footer_width - controls_width - gap);
    auto const  camera_y = stack_camera && !hide_camera ? bottom_row - band - gap : bottom_row;
    if (!hide_camera) {
        build_camera_toolbar(root, {stack_camera ? footer_left : footer_left + controls_width + gap, camera_y, camera_width, band});
    }
    if (nav && !level->source_edit && camera_y - gap - top_row >= 29.F) {
        float const nav_width = std::min(footer_width, 410.F);
        float const width = nav_width - 12.F;
        bool const  compact = width < 333.F;
        float const content = compact ? 118.F : 83.F;
        float const height = std::min(content, camera_y - gap - top_row);
        auto&       panel = group("viewport.navigation", {footer_left, camera_y - gap - height, nav_width, height}, L"Navigation tools");
        auto&       palette = scroll(panel, "viewport.navigation.tools", {0.F, 0.F, width, height}, L"Navigation authoring",
                                     level->navigation_tools_y, content);
        auto const  slot = [=](unsigned i) {
            unsigned const columns = compact ? 2U : 4U;
            float const    cell = (width - 6.F) / columns;
            return Box{3.F + (i % columns) * cell, 49.F + (i / columns) * 35.F, cell, 29.F};
        };
        label(palette, "viewport.navigation.status", {7.F, 2.F, width - 14.F, 22.F}, navigation_status, live, true);
        auto const legend = !navigation_settings ? L"" : dirty ? L"Save Scene to keep changes" : L"Blue bounds · Orange exclusions";
        label(palette, "viewport.navigation.legend", {7.F, 24.F, width - 14.F, 22.F}, legend, muted, true);
        button(palette, "viewport.navigation.settings", slot(0), L"Settings…", [this] { show_navigation_settings(); });
        auto const count = navigation_settings ? navigation_settings->exclusions.size() : 0U;
        auto const exclusions = compact ? L"Exclude…" : std::format(L"Exclusions ({})", count);
        button(
            palette, "viewport.navigation.exclusions", slot(1), exclusions, [this] { show_navigation_exclusions(); },
            navigation_settings.has_value());
        tooltips["viewport.navigation.exclusions"] = std::format(L"{} exclusion volumes (orange).", count);
        auto& preview = button(
            palette, "viewport.navigation.preview", slot(2), L"Preview", [this] { send_asset({.action = AssetAction::PreviewNavigation}); },
            navigation_settings.has_value() && !navigation_busy);
        style_button(preview, Icon::None, navigation_preview);
        tooltips[preview.id] = L"Show walkable samples from the current bounds, exclusions, and collision geometry.";
        if (navigation_busy) {
            button(palette, "viewport.navigation.cancel", slot(3), L"Cancel",
                   [this] { send_asset({.action = AssetAction::CancelNavigation}); });
        } else {
            button(
                palette, "viewport.navigation.bake", slot(3), L"Bake", [this] { send_asset({.action = AssetAction::BakeNavigation}); },
                navigation_settings.has_value());
            tooltips["viewport.navigation.bake"] = L"Bake walkable samples for path queries. Save the Scene to persist the bake.";
        }
        for (auto& child : palette.children) {
            child->placement.y -= level->navigation_tools_y;
        }
        scrollbar(panel, "viewport.navigation.scroll", {width, 0.F, 10.F, height}, level->navigation_tools_y, content);
    }
    if (path) {
        float const samples_y = sculpt || nav || footer_width < controls_width + camera_width + sample_width + 2.F * gap
                                    ? performance_top + (performance_height > 0.F ? performance_height + gap : 0.F)
                                    : bottom_row;
        auto&       samples =
            label(root, "viewport.samples",
                  {.x = right - sample_width, .y = samples_y, .width = std::max(0.F, sample_width - action_width), .height = band},
                  sample_progress);
        samples.on_paint = [heading_style = ui_style->role(TextRole::Heading)](Item const& self, DrawList& out) {
            if (self.label.empty()) {
                return;
            }
            auto const b = self.bounds;
            surface(out, b, viewport_overlay, true);
            if (b.width > 24.F)
                caption(out, {.x = b.x + 12.0F, .y = b.y, .width = b.width - 24.0F, .height = b.height}, self.label, heading_style, text);
        };
        if (!inspect)
            return;
        auto&      inspector = level->path_inspector;
        bool const counters = graphics::graphics_diagnostics_options().ray_counters;
        if (counters && !inspector.pinned)
            inspector = {};
        bool const finished = completed_frame && completed_frame->path_samples_total >= renderer::path_sample_limit(frame);
        auto const title = inspector.pinned     ? L"Dismiss"
                           : inspector.active() ? L"Cancel"
                           : finished           ? L"Restart & inspect"
                                                : L"Inspect path";
        auto&      action =
            button(root, "viewport.inspect", {right - action_width + gap, samples_y, action_width - gap, band}, title, [this, level] {
                auto& state = level->path_inspector;
                state =
                    state.active() ? PathInspector{} : PathInspector{.output = frame.output, .armed = true, .pending = {}, .pinned = {}};
                request();
            });
        action.enabled = !counters || inspector.active();
        style_button(action, Icon::None, inspector.active());
        tooltips[action.id] = counters ? L"Disable ray counters to inspect a path."
                                       : L"Pin the first new sample at a pixel. If accumulation has finished, picking restarts this view.";
        if (!inspector.active())
            return;
        auto const* hit = inspector.pinned && inspector.pinned->path_inspection ? &*inspector.pinned->path_inspection : nullptr;
        float const width = std::min(available, 376.F);
        float const height = hit ? std::min(278.F, bottom_row - top_row - gap) : band;
        float const y = samples_y == bottom_row ? samples_y - gap - height : std::min(bottom_row - height, samples_y + band + gap);
        auto&       readout = group("viewport.inspection", {right - width, y, width, height}, L"Path inspection");
        if (!hit) {
            label(readout, "viewport.inspection.status", {10.F, 0.F, width - 20.F, band},
                  inspector.armed     ? L"Pick a pixel. Finished views restart on pick."
                  : inspector.pending ? L"Waiting for the next path sample..."
                                      : L"No sample recorded.");
            return;
        }
        std::array const names{
            L"Unlit",        L"Emission", L"Direct diffuse", L"Direct specular", L"Indirect diffuse", L"Indirect specular",
            L"Transmission", L"Medium",   L"Background",     L"Raw RGB"};
        static_assert(names.size() == static_cast<unsigned>(renderer::TransportTerm::Count) + 1);
        label(readout, "viewport.inspection.pixel", {10.F, 0.F, width - 20.F, 29.F},
              std::format(L"Pixel ({}, {})   Sample {}   Linear RGB", hit->pixel[0], hit->pixel[1], hit->sample + 1U), text, true);
        float const line = (height - 33.F) / names.size();
        float const column = (width - 130.F) / 3.F;
        for (unsigned i = 0; i < names.size(); ++i) {
            bool const  total = i == hit->contributions.size();
            float const row = 29.F + line * i;
            auto        id = key("viewport.inspection.term", i);
            label(readout, id, {10.F, row, 117.F, line}, names[i], text, total);
            auto const& rgb = total ? hit->radiance : hit->contributions[i];
            for (unsigned c = 0; c < 3; ++c) {
                auto& cell =
                    label(readout, key(id, c), {126.F + column * c, row, column, line}, std::format(L"{:.4g}", rgb[c]), text, total);
                tooltips[cell.id] = std::format(L"{}  {} = {:.9g}", names[i], L"RGB"[c], rgb[c]);
            }
        }
    }
}

std::optional<ui::Dock> Workspace::State::dock_target(Point position) const {
    const std::array zones{ui::DockDropZone{ui::Dock::Left, box(regions_.left_dock.tabs)},
                           ui::DockDropZone{ui::Dock::Right, box(regions_.right_dock.tabs)},
                           ui::DockDropZone{ui::Dock::Bottom, box(regions_.bottom_dock.tabs)}};
    return ui::dock_drop_target(box(regions_.viewport_frame), dock_drop_size, zones, position);
}

Workspace::State::Box Workspace::State::dock_preview_bounds(DockPanel panel, ui::Dock side) const {
    auto docks = layout;
    select_dock_panel(docks, panel, dock_side(side));
    auto floating = floating_panels;
    floating.reset(static_cast<unsigned>(panel));
    RECT const client{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    auto const chrome = chrome_metrics();
    auto const predicted =
        workspace_layout(client, docks, false, floating, detached_document ? chrome.title_height + 4 : chrome.dock_top(), chrome);
    auto area = dock_panel_region(predicted, panel);
    for (auto const* column : {&predicted.left_dock, &predicted.right_dock, &predicted.bottom_dock}) {
        if (column->active == panel) {
            area.top = column->tabs.top;
            return box(area);
        }
    }
    return {};
}

bool Workspace::State::document_drag_out(Point point) const {
    auto const chrome = chrome_metrics();
    return point.y < static_cast<float>(chrome.title_height) - 6.F || point.y > static_cast<float>(chrome.dock_top()) + 3.F ||
           point.x < 0.F || point.x >= width;
}

void Workspace::State::bind_document_tab_drag(Item& item, DocumentTab const& tab) {
    tooltips[item.id] = detached_document ? shortcut_hint(Action::RedockDocument, L"Drag to the main window’s document tabs to dock")
                                          : L"Drag out of the document tabs to detach";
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
        if (panel && detached_panel == panel) {
            bool const dock = screen && panel_dock_target && panel_dock_target(*panel, *screen);
            preview.action = dock ? L"Dock panel" : L"Keep floating";
            preview.floating = false;
            preview.color = dock ? accent : warning;
        } else if (panel) {
            if (auto const side = dock_target(*point)) {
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
    caption(out, {card.x + inset, card.y + 4.F, card.width - inset - 8.F, 23.F}, preview.title, ui_style->role(TextRole::Heading), text);
    caption(out, {card.x + inset, card.y + 27.F, card.width - inset - 8.F, 22.F}, preview.action, ui_style->role(TextRole::Control),
            preview.color);
}

void Workspace::State::place_panel(DockPanel panel, std::optional<DockSide> side, std::optional<DockPanel> before) {
    auto next = layout;
    if (before) {
        move_dock_tab_before(next, panel, *before);
    }
    select_dock_panel(next, panel, side);
    if (width - 2.F * WorkspaceLayout::gap < 810.F && dock_panel_side(next, panel) != DockSide::Bottom) {
        // The narrow layout presents side panels in one strip.
        next.left_dock_tab = next.right_dock_tab = panel;
    }
    focus_viewport = false;
    apply_layout(next);
}

void Workspace::State::toggle_panel(DockPanel panel) {
    if (floating_panels.test(static_cast<unsigned>(panel))) {
        send_panel({PanelAction::Activate, panel});
        return;
    }
    arrange_workspace();
    if (!IsRectEmpty(&dock_panel_region(regions_, panel))) {
        auto next = layout;
        set_panel_visible(next, panel, false);
        apply_layout(next);
    } else {
        place_panel(panel);
    }
}

std::optional<DockPanel> Workspace::State::dock_tab_at(Point point, DockPanel excluding) {
    for (unsigned i = 0; i < pane_names.size(); ++i) {
        auto const panel = static_cast<DockPanel>(i);
        if (auto const* tab = tree.find(panel_tab_id(panel)); panel != excluding && tab && tab->bounds.contains(point)) {
            return panel;
        }
    }
    return std::nullopt;
}

void Workspace::State::dock_drag(Item& item, DockPanel panel) {
    auto const detached = detached_panel == panel;
    tooltips[item.id] = detached ? L"Drag to a main window dock edge, or use the tab’s context menu"
                                 : L"Drag to move this panel. Open the context menu for docking actions.";
    ui::bind_context(item, [this, panel](Box anchor) {
        std::vector<MenuItem> items;
        auto const            add = [&](std::string id, std::wstring name, DockSide side) {
            items.push_back({.id = std::move(id), .label = std::move(name), .choose = [this, panel, side] {
                                 if (detached_panel == panel) {
                                     send_panel({.action = PanelAction::Dock, .panel = panel, .side = side});
                                 } else {
                                     place_panel(panel, side);
                                 }
                             }});
        };
        add("dock.left", L"Dock left", DockSide::Left);
        add("dock.right", L"Dock right", DockSide::Right);
        add("dock.bottom", L"Dock at bottom", DockSide::Bottom);
        if (!detached_panel) {
            items.push_back({.id = "dock.detach_pane", .label = L"Detach panel", .choose = [this, panel] {
                                 send_panel({PanelAction::Detach, panel});
                             }});
        }
        open_menu("menu.dock.tab", anchor, std::move(items));
    });
    auto const id = item.id;
    docking_drag.bind(
        item,
        [this, panel, detached](Point position) -> std::optional<ui::Dock> {
            if (detached) {
                auto const screen = window.screen_point(position);
                return screen && panel_dock_target && panel_dock_target(panel, *screen) ? std::optional(ui::Dock::Fill) : std::nullopt;
            }
            return dock_target(position);
        },
        [this] { request(false); },
        [this, panel, detached](ui::Dock target, Point position) {
            if (detached) {
                send_panel({PanelAction::Dock, panel, window.screen_point(position)});
            } else {
                place_panel(panel, dock_side(target), dock_tab_at(position, panel));
            }
        },
        [this, panel, id, detached](Point position) {
            if (!detached) {
                if (auto const* source = tree.find(id); source && !source->bounds.contains(position)) {
                    send_panel({PanelAction::Detach, panel, window.screen_point(position)});
                }
            }
        },
        [this, panel](std::optional<Point> point) { preview_tab_drag(point, pane_names[static_cast<unsigned>(panel)], panel); });
}

void Workspace::State::build_chrome(Item& root) {
    for (auto const [dock, side] : {std::pair{&regions_.left_dock, DockSide::Left}, std::pair{&regions_.right_dock, DockSide::Right},
                                    std::pair{&regions_.bottom_dock, DockSide::Bottom}}) {
        auto const b = box(dock->tabs);
        if (b.empty() || dock->count == 0U) {
            continue;
        }
        bool const           bottom = side == DockSide::Bottom;
        auto&                tabs = region(root, key("dock.tabs", static_cast<unsigned>(side)), Role::TabList, b,
                                           bottom                   ? L"Bottom dock"
                                           : side == DockSide::Left ? L"Left dock"
                                                                    : L"Right dock",
                                           header);
        auto const           cell = std::min(bottom ? 132.F : b.width, (b.width - 8.F) / static_cast<float>(dock->count));
        constexpr std::array icons{Icon::Hierarchy, Icon::List, Icon::Folder, Icon::Log, Icon::Diagnostics};
        for (unsigned i = 0; i < dock->count; ++i) {
            auto const pane = dock->panels[i];
            auto const active = dock->active == pane;
            auto&      tab = button(
                tabs, panel_tab_id(pane), {4.F + static_cast<float>(i) * cell, 3.F, cell - 3.F, 26.F},
                pane_names[static_cast<unsigned>(pane)],
                [this, pane, bottom] {
                    if (bottom) {
                        toggle_panel(pane);
                    } else {
                        place_panel(pane);
                    }
                },
                true, active, Role::Tab);
            style_button(tab, icons[static_cast<unsigned>(pane)], active, cell < 80.F, true);
            dock_drag(tab, pane);
        }
        ui::bind_tabs(tabs, tree, dock->active ? panel_tab_id(*dock->active) : std::string{});
    }
    splitter(root, box(regions_.left_dock.splitter), Splitter::LeftDock);
    splitter(root, box(regions_.right_dock.splitter), Splitter::RightDock);
    splitter(root, box(regions_.bottom_dock.splitter), Splitter::Drawer);
}

void Workspace::State::build_status(Item& root) {
    auto const  chrome = chrome_metrics();
    float const status_h = static_cast<float>(chrome.status_height);
    auto& footer = region(root, "workspace.status", Role::Group, {.x = 0.0F, .y = height - status_h, .width = width, .height = status_h},
                          L"Status", header);
    footer.on_paint = [](Item const& self, DrawList& out) {
        out.rectangle(self.bounds, header);
        out.rectangle({.x = 0.0F, .y = self.bounds.y, .width = self.bounds.width, .height = 1.0F}, border);
    };
    bool const offer =
        !capture_pending && imported_asset && active_document(scene::DocumentKind::Scene) && native_assets().find(imported_asset);
    float const message_width = std::max(0.0F, width - (capture_pending ? 421.0F : offer ? 434.F : 310.0F));
    if (offer) {
        button(
            footer, "status.place", {14.F + message_width, 2.F, 118.F, status_h - 4.F}, L"Place in Scene",
            [this, id = imported_asset] { send_asset({.action = AssetAction::Place, .asset = id}); }, command_available(Action::AddMenu));
    }
    if (!import_progress.empty()) {
        ui::task_progress(footer, "import.progress", {14.F, 1.F, message_width, status_h - 2.F}, *ui_style, import_progress, std::nullopt,
                          cancel_import);
    } else {
        label(footer, "status.message", {.x = 14.0F, .y = 0.0F, .width = message_width, .height = status_h}, status, muted);
    }
    if (capture_pending) {
        button(footer, "status.capture.cancel", {14.F + message_width, 2.F, 104.F, status_h - 4.F}, L"Cancel export",
               [this] { send({.action = Action::CancelCapture}); });
    }
    auto const save_status = unsaved_actions ? std::format(L"Unsaved ({})", unsaved_actions) : L"Saved";
    Box const  save_bounds{width - 293.F, 1.F, 106.F, status_h - 2.F};
    if (detached_panel) {
        label(footer, "status.save", save_bounds, save_status, unsaved_actions ? warning : muted);
    } else {
        style_button(button(footer, "status.save", save_bounds, save_status, [this] { send({.action = Action::Open}); }), Icon::None,
                     unsaved_actions > 0, false, true, true);
        tooltips["status.save"] = L"Project actions and save status";
    }
    label(footer, "status.utilization", {.x = width - 183.0F, .y = 0.0F, .width = 176.0F, .height = status_h},
          std::format(L"GPU {}  \u00b7  CPU {}", percentage(system_load.gpu), percentage(system_load.cpu)), muted);
}

void Workspace::State::build_detached_header(Item& root) {
    auto& caption = add_window_caption(root, window, width, {}, *ui_style);
    for (auto const& child : caption.children) {
        tooltips[child->id] = child->label;
    }
    float const cap_h = caption.placement.height;
    float const tab_h = std::min(cap_h - 8.F, ui_style->control_height() + 1.F);
    auto const  tab_width = std::clamp(width - window_caption_buttons_width(window) - 48.F, 0.F, 230.F);
    Box const   bounds{8.F, std::max(2.F, (cap_h - tab_h) * .5F), tab_width, tab_h};
    if (detached_panel) {
        auto const panel = *detached_panel;
        auto& tab = button(caption, panel_tab_id(panel), bounds, pane_names[static_cast<unsigned>(panel)], [] {}, true, true, Role::Tab);
        style_button(tab, Icon::None, true, false, true);
        dock_drag(tab, panel);
    } else if (auto const* tab = active_tab()) {
        auto const title = tab->title + (tab_dirty(*tab) ? L" *" : L"");
        auto&      handle = button(caption, key("document.tab", tab->view), bounds, title, [] {}, true, true, Role::Tab);
        style_button(handle, Icon::None, true, false, true);
        bind_document_tab_drag(handle, *tab);
    }
}

void Workspace::State::open_menu(std::string id, Box anchor, std::vector<MenuItem> entries, bool searchable, bool viewport_owner) {
    // The popup takes keyboard focus on the next rebuild. Commit the
    // current field while it still addresses the original Inspector row.
    flush_edit();
    popup_menu.open(std::move(id), anchor, std::move(entries), searchable,
                    viewport_owner ? std::function<void()>([this] { pending_viewport_focus = true; }) : std::function<void()>{});
}

void Workspace::State::close_menu() { popup_menu.close(); }

void Workspace::State::build_menu(Item& root) {
    auto const menu_style = ui_style->role(TextRole::Control);
    popup_menu.build(root, {.width = width, .height = height}, [this, menu_style](Item& row, MenuItem const& entry) {
        style_button(row, Icon::None, false, false, true);
        if (entry.thumbnail) {
            row.on_paint = [thumbnail = entry.thumbnail, menu_style](Item const& self, DrawList& out) {
                auto const bounds = self.bounds;
                auto const side = bounds.height - 6.F;
                if (self.focused || self.hovered) {
                    surface(out, bounds, selected, self.focused);
                }
                thumbnail(out, {.x = bounds.x + 4.F, .y = bounds.y + 3.F, .width = side, .height = side});
                caption(out, {.x = bounds.x + side + 13.F, .y = bounds.y, .width = bounds.width - side - 18.F, .height = bounds.height},
                        self.label, menu_style, self.enabled ? text : muted);
            };
            tooltips[row.id] = row.label;
        } else {
            if (row.label.find(L'\t') != std::wstring::npos) {
                row.on_paint = [menu_style](Item const& self, DrawList& out) {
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
                    auto const      hint_width = std::ceil(TextLine(hint, content.height, menu_style).width());
                    auto const      minimum_title = std::min(72.F, TextLine(title, content.height, menu_style).width());
                    constexpr float gap = 16.F;
                    if (hint.empty() || content.width < minimum_title + gap + hint_width) {
                        caption(out, content, title, menu_style, foreground);
                        return;
                    }
                    caption(out, {.x = content.x, .y = content.y, .width = content.width - hint_width - gap, .height = content.height},
                            title, menu_style, foreground);
                    caption(out, {.x = content.right() - hint_width, .y = content.y, .width = hint_width, .height = content.height}, hint,
                            menu_style, self.enabled ? muted : foreground);
                };
            }
            if (!entry.tooltip.empty()) {
                tooltips[row.id] = entry.tooltip;
            }
        }
    });
}

void Workspace::State::arrange_workspace() {
    refresh_ui_style(false);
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
    auto const  chrome = chrome_metrics();
    int const   detached_top = chrome.title_height + 4;
    auto const* tab = active_tab();
    bool const  settings = tab && tab->document.kind == scene::DocumentKind::ProjectSettings;
    auto        visible = layout;
    if (settings) {
        visible.outliner_visible = visible.details_visible = false;
    }
    regions_ =
        workspace_layout(client, visible, focus_viewport, floating_panels, detached_document ? detached_top : chrome.dock_top(), chrome);
    if (settings && !detached_document && regions_.bottom_dock.active &&
        box(regions_.viewport_frame).height < WorkspaceLayout::minimum_viewport_height) {
        // A minimum-height drawer can otherwise leave only the Settings header.
        // Reclaim its space for this tab without changing the saved dock state.
        auto        excluded = floating_panels;
        auto const& drawer = regions_.bottom_dock;
        for (unsigned i = 0; i < drawer.count; ++i) {
            excluded.set(static_cast<unsigned>(drawer.panels[i]));
        }
        regions_ = workspace_layout(client, visible, focus_viewport, excluded, chrome.dock_top(), chrome);
    }
    auto root = node("workspace", Role::Window, {.x = 0.0F, .y = 0.0F, .width = width, .height = height}, L"TajsEngine");
    root.style = ui_style;
    root.on_paint = [](Item const& self, DrawList& out) { out.rectangle(self.bounds, canvas); };
    float const status_h = static_cast<float>(chrome.status_height);
    if (detached_panel) {
        regions_ = {};
        build_detached_header(root);
        float const top = static_cast<float>(detached_top);
        Box const   area{3.F, top, width - 6.F, std::max(0.F, height - top - status_h - 3.F)};
        switch (*detached_panel) {
            case DockPanel::Outliner:
                build_outliner(root, area);
                break;
            case DockPanel::Details:
                build_details(root, area);
                break;
            case DockPanel::Content:
                regions_.assets = {3, detached_top, client.right - 3, client.bottom - chrome.status_height - 3};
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
        build_detached_header(root);
        float const top = static_cast<float>(detached_top);
        Box const   bounds{3.F, top, width - 6.F, std::max(0.F, height - top - status_h - 3.F)};
        if (tab->project_settings && tab->project_settings_state->project_selected) {
            build_project_settings_document(root, bounds, *tab);
        } else if (preferences_view) {
            build_preferences(root, bounds);
        }
    } else if (detached_document && !active_document(scene::DocumentKind::Scene)) {
        if (tab) {
            build_detached_header(root);
            float const top = static_cast<float>(detached_top);
            build_asset_document(root, {3.F, top, width - 6.F, std::max(0.F, height - top - status_h - 3.F)}, *tab);
        }
    } else {
        if (detached_document) {
            build_detached_header(root);
        } else {
            build_header(root);
        }
        if (settings) {
            auto const bounds = box(regions_.viewport_frame);
            if (tab->project_settings && tab->project_settings_state->project_selected) {
                build_project_settings_document(root, bounds, *tab);
            } else if (preferences_view) {
                build_preferences(root, bounds);
            }
        } else if (tab && tab->document.kind == scene::DocumentKind::Scene) {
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

void Workspace::resize(float const w, float const h, float const dpi) {
    auto& s = *state_;
    s.refresh_ui_style(false);
    bool const dpi_changed = std::isfinite(dpi) && dpi > 0.F && dpi != s.dpi_scale;
    if (w == s.width && h == s.height && !dpi_changed) {
        return;
    }
    s.width = w;
    s.height = h;
    if (std::isfinite(dpi) && dpi > 0.F) {
        s.dpi_scale = dpi;
    }
    s.request();
}

Rect Workspace::viewport_rect() {
    state_->arrange_workspace();
    return state_->active_document(scene::DocumentKind::Scene) ? State::box(state_->regions_.viewport) : Rect{};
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
                auto const  tip_style = s.ui_style->role(TextRole::Control);
                float const width = std::max(
                    18.0F, std::min(s.width - 8.0F, std::clamp(TextLine(tip->second, 27.0F, tip_style).width() + 14.0F, 80.0F, 450.0F)));
                float const      height = std::min(std::max(1.0F, s.height - 8.0F),
                                                   measure_text(tip->second, width - 14.0F, tip_style, TextOverflow::Wrap).height + 12.0F);
                State::Box const b{.x = std::clamp(hover->bounds.x, 4.0F, std::max(4.0F, s.width - width - 4.0F)),
                                   .y = std::clamp(hover->bounds.bottom() + 4.0F, 4.0F, std::max(4.0F, s.height - height - 4.0F)),
                                   .width = width,
                                   .height = height};
                State::surface(s.draws, b, State::header, true);
                State::caption(s.draws, {.x = b.x + 7.0F, .y = b.y + 6.0F, .width = b.width - 14.0F, .height = b.height - 12.0F},
                               tip->second, tip_style, State::text, TextOverflow::Wrap);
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
    if (!s.play.expired() && s.play_key(event)) {
        return true;
    }
    // Mouse look hides the cursor, which can pass over viewport overlays.
    if (event.type == InputType::Wheel && s.window.mouse_look_active() && viewport_input_allowed() && s.viewport_input)
        return s.viewport_input(event, viewport_rect()) != InputReply::Ignored;
    if (event.type == InputType::KeyDown && event.key == VK_ESCAPE && s.tree.captured()) {
        return s.tree.dispatch(event);
    }
    if (event.type == InputType::PointerDown && !s.popup_menu.open() && !s.modal) {
        s.graph_input_focus = State::GraphInputFocus::None;
        auto const* tab = s.active_tab();
        if (tab && tab->scene_state) {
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
    state_->poll_live_world();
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

void Workspace::set_viewport_input(std::function<ui::InputReply(ui::InputEvent const&, ui::Rect)> input) {
    state_->viewport_input = std::move(input);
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
    state_->pending_focus = panel_tab_id(panel);
    state_->request();
}

void Workspace::set_history(HistoryScope scope, scene::HistoryPreview undo, scene::HistoryPreview redo) {
    state_->history_scope = scope;
    state_->undo = std::move(undo);
    state_->redo = std::move(redo);
    state_->request();
}

void Workspace::set_view(std::wstring scene_name, std::wstring project_name, bool const dirty, TransformTool tool,
                         renderer::FrameOptions frame, EditorPreferences const& preferences, bool const project_open) {
    auto&      s = *state_;
    bool const update_title = s.scene_name != scene_name || s.dirty != dirty;
    if (frame.output != s.frame.output || frame.normal_comparison != s.frame.normal_comparison) {
        s.completed_frame.reset();
        s.timing.clear();
        s.gpu_timing.clear();
        s.sample_progress.clear();
        s.fallback.clear();
    }
    s.scene_name = std::move(scene_name);
    s.project_name = std::move(project_name);
    s.dirty = dirty;
    s.transform_tool = tool;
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
    auto const next_profile = preferences.typography_profile();
    if (s.typography_profile != next_profile) {
        s.typography_profile = next_profile;
        s.refresh_ui_style(true);
    } else {
        s.refresh_ui_style(false);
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

void Workspace::set_import_progress(std::wstring text, std::function<void()> cancel) {
    auto& s = *state_;
    if (s.import_progress != text || bool(s.cancel_import) != bool(cancel)) {
        s.import_progress = std::move(text);
        s.cancel_import = std::move(cancel);
        s.request();
    }
}

void Workspace::set_status(std::wstring value, assets::AssetId imported) {
    auto& s = *state_;
    if (s.imported_asset != imported) {
        s.imported_asset = imported;
        s.request();
    }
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

void Workspace::set_pipeline_status(std::wstring detail, bool failed, bool gpu_validation) {
    auto& s = *state_;
    if (s.pipeline_status != detail || s.pipeline_failed != failed || s.pipeline_validation != gpu_validation) {
        s.pipeline_validation = gpu_validation;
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

void Workspace::set_quality_preview(std::optional<renderer::FrameAvailability> const& published) {
    auto& s = *state_;
    // A cached result belongs to a particular recorded view. Previewing a
    // different request may reuse its capabilities, never its cache hits.
    auto availability = published;
    if (availability) {
        availability->directional_shadow_cached = false;
        availability->local_shadows_cached = false;
        availability->probes_cached = false;
        availability->reference_cached = false;
        availability->atmosphere_cached = false;
    }
    if (s.quality_preview != availability) {
        s.quality_preview = availability;
        // Method rows also show the latest fallback, even in filtered results.
        if (s.tree.find("project.settings.search")) {
            s.request(true);
        }
    }
}

void Workspace::set_completed_frame(std::shared_ptr<renderer::CompletedRenderFrame const> completed) {
    auto& s = *state_;
    if (s.completed_frame == completed) {
        return;
    }
    // Warnings follow the completed plan immediately, even during HUD throttling.
    std::vector<std::wstring> messages;
    if (completed) {
        auto warn = [&](std::wstring_view message) {
            if (!std::ranges::contains(s.fallback, message)) {
                core::log_format(core::LogLevel::Warning, "renderer", "Viewport {} frame {} ({}): {}", completed->context.view_id,
                                 completed->frame_id, utf8(renderer::outputs[static_cast<unsigned>(completed->plan.requested.output)].name),
                                 utf8(message));
            }
            messages.emplace_back(message);
        };
        auto const& mips = completed->workload.material_mips;
        if (completed->plan.available() && mips.memory_pressure && mips.streamed)
            warn(mips.pressure_reduced ? L"VRAM pressure. Reduced texture detail. See Diagnostics for counts."
                                       : L"VRAM pressure. Finer texture uploads paused.");
        for (auto reason : completed->plan.fallback_reasons()) {
            using enum renderer::FrameFallback;
            if (reason == IneligibleOcclusion || reason == PathOwnsLighting || reason == ReferenceDenoiseBypassed ||
                reason == DepthHistoryUnavailable)
                continue;
            warn(renderer::fallback_label(reason));
        }
    }
    if (messages != s.fallback) {
        s.fallback = std::move(messages);
        s.request(true);
    }
    // Keep the text stable between refreshes. The diagnostics recorder still receives every raw completion.
    auto const&             prior = s.completed_frame;
    constexpr std::uint64_t refresh_ns = 200'000'000;
    bool const continuous = prior && completed && prior->renderer_id == completed->renderer_id &&
                            prior->context.view_id == completed->context.view_id && prior->context.host_id == completed->context.host_id &&
                            prior->context.project_generation == completed->context.project_generation &&
                            prior->context.cadence_epoch == completed->context.cadence_epoch &&
                            prior->cpu_clock_domain == completed->cpu_clock_domain && completed->record_begin_ns > prior->record_begin_ns &&
                            prior->plan.effective.output == completed->plan.effective.output && prior->status == completed->status &&
                            prior->plan.effective.normal_comparison == completed->plan.effective.normal_comparison &&
                            prior->plan.available() == completed->plan.available();
    bool const inspected = completed && completed->plan.effective.path_pixel;
    if (inspected || (completed && completed->plan.integrates_paths() &&
                      (completed->path_samples_total >= renderer::path_sample_limit(completed->plan.effective)) !=
                          (prior && prior->path_samples_total >= renderer::path_sample_limit(prior->plan.effective))))
        s.request();
    if (!inspected && continuous && completed->record_begin_ns - prior->record_begin_ns < refresh_ns &&
        prior->plan.integrates_paths() == completed->plan.integrates_paths() &&
        (!completed->plan.integrates_paths() || completed->path_samples_total < renderer::path_sample_limit(completed->plan.effective)) &&
        (prior->viewport_seconds || !completed->viewport_seconds) && (prior->scene_gpu_ms() || !completed->scene_gpu_ms())) {
        return;
    }
    s.completed_frame = std::move(completed);
    std::wstring timing;
    std::wstring gpu_timing;
    std::wstring sample_progress;
    if (s.completed_frame) {
        double const seconds = s.completed_frame->viewport_seconds;
        timing = seconds > 0.0 ? std::format(L"FPS {:.0f}  ·  {:.2f} ms", 1.0 / seconds, seconds * 1000.0) : L"FPS —";
        auto const& plan = s.completed_frame->plan;
        if (plan.available() && plan.integrates_paths()) {
            auto const mode = plan.effective.output == renderer::Output::PathReference ? L"Path Reference" : L"Path Transport";
            sample_progress = std::format(L"{} · {} spp", mode, s.completed_frame->path_samples_total);
        }
        if (plan.available()) {
            if (auto const ms = s.completed_frame->scene_gpu_ms()) {
                gpu_timing = std::format(L"Scene GPU {:.2f} ms", *ms);
            } else {
                gpu_timing = L"Scene GPU —";
            }
        }
    }
    if (timing != s.timing || gpu_timing != s.gpu_timing || sample_progress != s.sample_progress) {
        bool const rows_changed = timing.empty() != s.timing.empty() || gpu_timing.empty() != s.gpu_timing.empty();
        s.timing = std::move(timing);
        if (auto* readout = s.tree.find("viewport.timing")) {
            readout->label = s.timing;
        }
        s.gpu_timing = std::move(gpu_timing);
        s.sample_progress = std::move(sample_progress);
        if (auto* readout = s.tree.find("viewport.gpu_timing")) {
            readout->label = s.gpu_timing;
        }
        if (auto* readout = s.tree.find("viewport.samples")) {
            readout->label = s.sample_progress;
        }
        s.request(rows_changed);
    }
}

void Workspace::bind_diagnostics(std::shared_ptr<DiagnosticsView> view) {
    auto& s = *state_;
    s.diagnostics_hud = !view || view->settings.show_hud;
    s.diagnostics_gpu = !view || (view->settings.enabled && view->settings.gpu_timestamps);
    s.diagnostics_view = std::move(view);
    s.request();
}

void Workspace::refresh_diagnostics() {
    auto& s = *state_;
    if (s.diagnostics_view && s.diagnostics_revision != s.diagnostics_view->revision) {
        s.diagnostics_revision = s.diagnostics_view->revision;
        auto const& settings = s.diagnostics_view->settings;
        bool const  gpu = settings.enabled && settings.gpu_timestamps;
        bool const  hud_changed = s.diagnostics_hud != settings.show_hud || s.diagnostics_gpu != gpu;
        s.diagnostics_hud = settings.show_hud;
        s.diagnostics_gpu = gpu;
        if (diagnostics_visible() || hud_changed) {
            s.request();
        }
    }
}

bool Workspace::diagnostics_visible() const {
    state_->arrange_workspace();
    return state_->detached_panel == DockPanel::Diagnostics || !IsRectEmpty(&state_->regions_.diagnostics);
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

void Workspace::close_panel() {
    if (state_->detached_panel && !state_->modal) {
        state_->send_panel({PanelAction::Close, *state_->detached_panel});
    }
}

void Workspace::hide_panel(DockPanel panel) {
    auto next = state_->layout;
    set_panel_visible(next, panel, false);
    state_->apply_layout(next);
}

bool Workspace::dock_panel(DockPanel panel, core::Point screen) {
    auto&      s = *state_;
    auto const point = s.window.client_point(screen);
    if (!point || s.modal || s.popup_menu.open()) {
        return false;
    }
    s.arrange_workspace();
    auto const dock = s.dock_target(*point);
    if (!dock) {
        return false;
    }
    s.place_panel(panel, dock_side(*dock), s.dock_tab_at(*point, panel));
    return true;
}

void Workspace::dock_panel(DockPanel panel, DockSide side) { state_->place_panel(panel, side); }

bool Workspace::document_drop_target(core::Point screen) const {
    auto const& s = *state_;
    auto const  point = s.window.client_point(screen);
    auto const  chrome = s.chrome_metrics();
    return point && !s.modal && !s.popup_menu.open() && point->y >= chrome.title_height && point->y < chrome.dock_top();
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
        if (auto const side = s.dock_target(*point)) {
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
                                     std::function<bool(core::Point)>            document_target,
                                     std::function<bool(DockPanel, core::Point)> panel_target) {
    state_->tab_drag_preview = std::move(preview);
    state_->document_dock_target = std::move(document_target);
    state_->panel_dock_target = std::move(panel_target);
}

void Workspace::transfer_panel_state(DockPanel panel, Workspace const& source) {
    if (panel == DockPanel::Content) {
        state_->content = source.state_->content;
    } else if (panel == DockPanel::Details) {
        state_->copied_values = source.state_->copied_values;
    } else if (panel == DockPanel::OutputLog) {
        state_->log_y = source.state_->log_y;
        state_->log_selected = source.state_->log_selected;
    }
    state_->request();
}

void Workspace::show_inspector() {
    state_->scene_view().details_y = 0.0F;
    state_->place_panel(DockPanel::Details);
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
    if (visible) {
        state_->place_panel(DockPanel::Content);
    } else {
        hide_panel(DockPanel::Content);
    }
}

void Workspace::toggle_asset_browser() { state_->toggle_panel(DockPanel::Content); }

void Workspace::toggle_output_log() { state_->toggle_panel(DockPanel::OutputLog); }

void Workspace::toggle_diagnostics() { state_->toggle_panel(DockPanel::Diagnostics); }

void Workspace::toggle_viewport_focus() {
    state_->focus_viewport = !state_->focus_viewport;
    state_->request();
}

void Workspace::search_outliner() {
    auto& s = *state_;
    s.place_panel(DockPanel::Outliner);
    s.arrange_workspace();
    s.tree.focus("outliner.search");
}

void Workspace::restore_layout(WorkspacePreferences preferences) {
    state_->focus_viewport = false;
    state_->apply_layout(preferences, false);
}
WorkspacePreferences const& Workspace::layout_preferences() const { return state_->layout; }

void Workspace::show_capture_menu(bool exporting, bool comparing, bool has_result) {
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
        {.id = "viewport.capture.compare",
         .label = comparing ? L"Comparing…" : command_menu_label(Action::CompareRenderers, s.keybindings),
         .choose = [&s] { s.send({.action = Action::CompareRenderers}); },
         .enabled = !comparing && s.command_available(Action::CompareRenderers)},
        {.id = "viewport.capture.open",
         .label = L"Open last comparison",
         .choose = [&s] { s.send({.action = Action::OpenComparison}); },
         .enabled = has_result},
        {.id = "viewport.capture.folder",
         .label = L"Show experiments folder",
         .choose = [&s] { s.send({.action = Action::OpenExperiments}); }},
    };
    if (exporting) {
        items.push_back({.id = "viewport.capture.cancel", .label = L"Cancel Converged Export", .choose = [&s] {
                             s.send({.action = Action::CancelCapture});
                         }});
    }
    s.open_menu("menu.viewport.capture", anchor->bounds, std::move(items), false, true);
}

void Workspace::show_open_menu(std::function<scene::HistoryPreview(Action)> const& preview) {
    auto&       s = *state_;
    auto const* anchor = s.tree.find("status.save");
    if (!anchor) {
        return;
    }
    auto const entry = [&s](Action action, std::wstring name = {}) {
        if (name.empty()) {
            name = command_menu_label(action, s.keybindings);
        }
        return State::MenuItem{.id = action_id(action) + ".menu",
                               .label = std::move(name),
                               .choose = [&s, action] { s.send({.action = action}); },
                               .enabled = s.command_available(action)};
    };
    std::vector<State::MenuItem> items{entry(Action::OpenFile), entry(Action::ImportAssets), entry(Action::NewScene),
                                       entry(Action::Save, s.save_label()), entry(Action::SaveAll)};
    items.push_back(entry(Action::SaveAs));
    for (auto action : {Action::Undo, Action::Redo, Action::UndoProject, Action::RedoProject}) {
        auto       item = entry(action);
        auto const proposal = preview ? preview(action) : scene::HistoryPreview{};
        item.enabled = !s.live_world() && can_restore(proposal);
        if (proposal.action) {
            auto const request = reviewed_action(action, s.history_scope, proposal.action);
            auto const label = std::wstring(command_descriptor(action)->label) + L" · " + wide(proposal.label);
            item.label = command_menu_label(action, s.keybindings, label);
            item.target_id = history_identity(request);
            // Menu tooltips borrow their text for the lifetime of the popup.
            auto& help = s.history_help[action];
            help = wide(proposal.label) + L"\n" + affected_documents(proposal);
            item.tooltip = help;
            item.choose = [&s, request] { s.send(request); };
        }
        items.push_back(std::move(item));
    }
    items.push_back(entry(Action::ProjectHistory));
    items.insert(items.end(),
                 {entry(Action::AddMenu, L"Add entity\u2026"), entry(Action::ProjectSettings), entry(Action::NewSceneViewport)});
    auto const primary_rows = items.size();
    items.insert(items.end(), {entry(Action::ToggleSimulation, s.simulation.expired() ? L"Simulate" : L"Stop simulation"),
                               entry(Action::PlayScene, s.play.expired() ? L"Play Scene" : L"Stop Play"), entry(Action::PlaySceneWalking),
                               entry(Action::PlaySceneWithoutPlayer), entry(Action::GeometryLab), entry(Action::UiGallery)});
    if (!s.detached_document || s.active_document(scene::DocumentKind::Scene)) {
        std::vector<State::MenuItem> panels;
        for (unsigned index = 0; index < pane_names.size(); ++index) {
            panels.push_back({.id = State::key("panels.show", index), .label = pane_names[index], .choose = [&s, index] {
                                  s.toggle_panel(static_cast<DockPanel>(index));
                              }});
        }
        items.push_back({.id = "project.panels", .label = L"Panels", .children = std::move(panels)});
    }
    s.popup_menu.open("menu.project.actions", anchor->bounds, std::move(items), false, {}, primary_rows);
}

void Workspace::show_history(std::function<std::vector<scene::HistoryPreview>(Action)> const& history) {
    auto& s = *state_;
    if (s.modal) {
        return;
    }
    // Keep an owned snapshot. Another host may edit or even replace the project
    // before the author acts on the displayed proposal.
    auto view = std::make_unique<State::HistoryView>();
    view->scope = s.history_scope;
    view->document = s.source_edit_name.empty() ? s.scene_name : s.source_edit_name;
    for (auto action : {Action::UndoProject, Action::RedoProject, Action::Undo, Action::Redo}) {
        view->stacks.emplace(action, history(action));
    }
    auto& form = s.begin_modal();
    form.title = L"Project history";
    form.history = std::move(view);
    s.select_history(form.history->stacks.at(Action::UndoProject).empty() && !form.history->stacks.at(Action::RedoProject).empty()
                         ? Action::RedoProject
                         : Action::UndoProject);
    auto const selected = s.review_browser.selected_key();
    if (!selected.empty()) {
        s.pending_focus = "history.review.row." + selected;
    }
}

void Workspace::State::select_history(Action action) {
    if (!modal || !modal->history) {
        return;
    }
    auto& view = *modal->history;
    view.action = action;
    std::vector<ui::ReviewEntry> rows;
    for (auto const& proposal : view.stacks.at(action)) {
        rows.push_back({.key = std::to_string(proposal.action),
                        .title = wide(proposal.label),
                        .detail = affected_documents(proposal),
                        .warning = !proposal.conflict.empty()});
    }
    review_browser.reset(std::move(rows));
    request();
}

void Workspace::State::build_history(Item& root, Modal const& form) {
    auto const& view = *form.history;
    auto const& entries = view.stacks.at(view.action);
    bool const  project = view.action == Action::UndoProject || view.action == Action::RedoProject;
    bool const  forward = view.action == Action::RedoProject || view.action == Action::Redo;
    auto const  undo_action = project ? Action::UndoProject : Action::Undo;
    auto const  redo_action = project ? Action::RedoProject : Action::Redo;
    float const w = std::min(width - 24.F, 860.F);
    float const h = std::min(height - 24.F, 540.F);
    float const row = ui_style->control_height();
    float const inner = w - 32.F;
    auto& dialog = ui::add_modal_dialog(root, "modal", {.width = width, .height = height}, {(width - w) * .5F, (height - h) * .5F, w, h},
                                        form.title, *ui_style);
    label(dialog, "modal.title", {16.F, 8.F, inner, row}, form.title, accent, true);

    bool const  stacked = inner < 500.F;
    float const direction_width = stacked ? inner : 222.F;
    float const scope_width = stacked ? inner : inner - direction_width - 12.F;
    float const top = 14.F + row;
    auto&       scope = dialog.add(node("history.scope", Role::TabList, {16.F, top, scope_width, row}, L"History scope"));
    button(
        scope, "history.project", {0.F, 0.F, 100.F, row}, L"Project",
        [this, forward] { select_history(forward ? Action::RedoProject : Action::UndoProject); }, true, project, Role::Tab);
    button(
        scope, "history.document", {104.F, 0.F, scope_width - 104.F, row}, view.scope.target ? view.document : L"No active document",
        [this, forward] { select_history(forward ? Action::Redo : Action::Undo); }, view.scope.target.has_value(), !project, Role::Tab);
    ui::bind_tabs(scope, tree, project ? "history.project" : "history.document");
    float const y = top + (stacked ? row + 4.F : 0.F);
    auto&       direction =
        dialog.add(node("history.direction", Role::TabList, {w - direction_width - 16.F, y, direction_width, row}, L"History direction"));
    float const cell = (direction_width - 4.F) * .5F;
    button(
        direction, "history.undo", {0.F, 0.F, cell, row}, std::format(L"Undo ({})", view.stacks.at(undo_action).size()),
        [this, undo_action] { select_history(undo_action); }, true, !forward, Role::Tab);
    button(
        direction, "history.redo", {cell + 4.F, 0.F, cell, row}, std::format(L"Redo ({})", view.stacks.at(redo_action).size()),
        [this, redo_action] { select_history(redo_action); }, true, forward, Role::Tab);
    ui::bind_tabs(direction, tree, forward ? "history.redo" : "history.undo");

    float const bottom = h - row - 12.F;
    float const body = y + row + 12.F;
    if (entries.empty()) {
        label(dialog, "history.empty", {16.F, body, inner, row}, forward ? L"Nothing to redo" : L"Nothing to undo", muted);
    } else {
        review_browser.build(dialog, "history.review", {16.F, body, inner, bottom - body - 12.F}, controls,
                             [this](std::string focus) {
                                 if (!focus.empty()) {
                                     pending_focus = std::move(focus);
                                 }
                                 request();
                             },
                             {});
    }
    auto const reviewed = reviewed_action(view.action, view.scope, entries.empty() ? 0 : entries.front().action);
    auto const selected = review_browser.selected_key();
    bool const next = !entries.empty() && selected == std::to_string(reviewed.history_action);
    if (!selected.empty() && !next) {
        label(dialog, "history.order", {16.F, bottom, inner - 208.F, row},
              forward ? L"Redo earlier actions first" : L"Undo newer actions first", muted);
    }
    auto& apply = button(
        dialog, "history.apply", {w - 216.F, bottom, 106.F, row}, forward ? L"Redo" : L"Undo",
        [this, reviewed] {
            finish_modal(0U);
            send(reviewed);
        },
        next && can_restore(entries.front()), true);
    apply.target_id = history_identity(reviewed);
    button(dialog, "modal.cancel", {w - 102.F, bottom, 86.F, row}, L"Close", [this] { finish_modal(2U); });
}

void Workspace::show_add_menu() {
    auto& s = *state_;
    auto  anchor = Rect{.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F};
    if (auto const* asset_add = s.tree.find("asset_document.add")) {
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
                          auto& view = scene_view();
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
        auto const  attribute = std::ranges::find(renderer::geometry_shortcuts, value);
        bool const  shifted = attribute != renderer::geometry_shortcuts.end();
        items.push_back({.id = State::key("output", index),
                         .label = (s.frame.output == value ? L"✓ " : L"") + std::wstring(renderer::outputs[index].name),
                         .choose = [&s, index] { s.send({.action = Action::SetOutput, .index = index}); },
                         .enabled = true,
                         .keywords = info.keywords,
                         .tooltip = info.legend,
                         .shortcut = shifted          ? 1U + static_cast<unsigned>(attribute - renderer::geometry_shortcuts.begin())
                                     : shortcut <= 9U ? shortcut
                                                      : 0U,
                         .shortcut_shift = shifted});
        static constexpr std::array sections{L"Scene", L"Lighting", L"Geometry", L"Materials"};
        auto&                       item = items.back();
        item.section = sections.at(static_cast<unsigned>(info.group));
        item.section_order = static_cast<unsigned>(info.group) * static_cast<unsigned>(renderer::viewport_outputs.size()) + shortcut;
        auto const token = "|" + utf8(renderer::outputs[index].file_stem) + "|";
        item.starred = s.layout.starred_outputs.contains(token);
        item.set_starred = [&s, token](bool starred) {
            auto       next = s.layout;
            auto&      favorites = next.starred_outputs;
            auto const pos = favorites.find(token);
            if (starred && pos == std::string::npos)
                favorites += token;
            else if (!starred && pos != std::string::npos)
                favorites.erase(pos, token.size());
            s.apply_layout(std::move(next));
        };
        if (value == renderer::Output::Lighting || value == renderer::Output::DirectSpecular) {
            // A numbered shortcut still selects the ordinary output directly.
            auto const active = s.frame.comparison_for(value);
            bool const surface = s.frame.allows_normal_comparison(value);
            auto const choice = [&](std::string id, std::wstring_view label, std::wstring_view section, std::wstring_view hint,
                                    bool enabled, renderer::NormalComparison next) {
                item.children.push_back(
                    {.id = std::move(id),
                     .label = std::format(L"{}{}", s.frame.output == value && next == active ? L"\u2713 " : L"", label),
                     .choose = [&s, index, next] { s.send({.action = Action::SetOutput, .index = index, .normal_comparison = next}); },
                     .enabled = enabled,
                     .tooltip =
                         enabled ? hint
                         : surface && s.frame.visibility_buffer()
                             ? L"Choose software ray shadows or Shadows Off. Shadow maps cannot separate the relief plane from hidden blockers."
                         : surface ? L"Requires raster visibility."
                                   : L"Requires surface lighting.",
                     .section = section});
            };
            static constexpr std::array hints{L"Use the material's current normal sampling.",
                                              L"Normalize four subpixel directions and shade their mean.",
                                              L"Widen roughness from the spread of four normalized directions.",
                                              L"Average four lighting responses. Single-normal guides use their mean direction."};
            for (unsigned i = 0; i < view_catalog::normal_filters.size(); ++i) {
                choice(item.id + ".normal." + renderer::normal_filter_names[i], view_catalog::normal_filters[i], L"Normal filtering",
                       hints[i], i == 0 || (surface && s.frame.visibility_buffer()),
                       {static_cast<renderer::NormalFilter>(i), active.hemisphere, active.relief});
            }
            static constexpr std::array corrections{L"Replace rejected normals with the geometric normal.",
                                                    L"Limit the length of filtered BC5 XY to 254/255 before reconstructing Z.",
                                                    L"Keep the tilt direction and rotate rejected normals toward the geometric normal.",
                                                    L"Limit BC5 XY first, then tilt any rejected normals.",
                                                    L"Keep outward normals at every view. Reflection can go dark at grazing angles. "
                                                    L"Secondary hits stay unchanged."};
            static_assert(corrections.size() == view_catalog::hemisphere_labels.size());
            for (unsigned i = 0; i < view_catalog::hemisphere_labels.size(); ++i) {
                choice(item.id + ".hemisphere." + renderer::hemisphere_names[i], view_catalog::hemisphere_labels[i],
                       L"Hemisphere correction", corrections[i], i == 0 || surface,
                       {active.filter, static_cast<renderer::HemisphereCorrection>(i), active.relief});
            }
            static constexpr std::array relief_hints{
                L"Keep the original coordinates and bump shading.",
                L"Shift material samples using the height map. Limit travel near grazing angles.",
                L"Find a recessed surface using the height map and bump scale in metres. Geometry stays fixed.",
                L"Also test the primary directional light against the height map when shadows are enabled. Local lights and secondary hits keep their visibility.",
                L"Evaluate direct light at the recessed point. Software rays test relief and external blockers. Indirect hits stay on the original geometry."};
            static_assert(relief_hints.size() == view_catalog::relief_labels.size());
            for (unsigned i = 0; i < view_catalog::relief_labels.size(); ++i) {
                auto const mode = static_cast<renderer::ReliefMode>(i);
                auto const label = mode == renderer::ReliefMode::Connected && renderer::maps_shadows(s.frame.technique)
                                       ? L"Connected relief (rays or shadows off)"
                                       : view_catalog::relief_labels[i];
                choice(item.id + ".relief." + renderer::relief_names[i], label, L"Height map", relief_hints[i],
                       i == 0 || (surface && s.frame.supports_relief(mode)), {active.filter, active.hemisphere, mode});
            }
        }
        if (value == renderer::Output::ShadowVisibility && s.completed_frame && s.completed_frame->workload.lights > 1) {
            auto& menu = items.back();
            menu.choose = {};
            for (unsigned slot = 0; slot < s.completed_frame->workload.lights && slot < 1024U; ++slot) {
                menu.children.push_back(
                    {.id = State::key("shadow-slot", slot),
                     .label = std::format(L"{}Light slot {}", s.frame.output == value && s.frame.debug_light == slot ? L"✓ " : L"", slot),
                     .choose = [&s, index, slot] { s.send({.action = Action::SetOutput, .index = index, .light_slot = slot}); },
                     .enabled = true});
            }
        }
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
    for (auto const& entry : s.content.scenes()) {
        auto const id = entry.metadata.id;
        auto const document = scene::DocumentKey{.kind = scene::DocumentKind::Scene, .id = id};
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
                             s.open_document(scene::DocumentKind::Scene, id);
                         }});
    }
    if (items.empty()) {
        items.push_back({.id = "menu.levels.empty", .label = L"No Scenes in this project", .choose = {}, .enabled = false});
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
    std::vector<State::MenuItem> menu{
        {.id = "parent.root", .label = L"Scene root", .choose = [&s, entity] { s.send({.action = Action::SetParent, .entity = entity}); }}};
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
