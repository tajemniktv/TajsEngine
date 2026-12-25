#include "engine/ui/gallery_examples.h"
#include "engine/ui/controls/review.h"

#include "engine/ui/controls/containers.h"
#include "engine/ui/controls/collection.h"
#include "engine/ui/controls/interactions.h"
#include "engine/ui/controls/inspection.h"
#include "engine/ui/text_layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <format>
#include <utility>

namespace tajs::ui {
namespace {
constexpr wchar_t    chevron = 0xe70d;
constexpr auto       dock_frame = "dock.frame";
constexpr std::array dock_sides{Dock::Left, Dock::Right, Dock::Bottom};
constexpr float      virtual_row = 30.F;

Widget& box(Widget& parent, std::string id, Role role, Rect bounds, std::wstring label, Color fill, Color stroke = {.a = 0.F}) {
    auto item = control_widget(std::move(id), role, bounds, std::move(label));
    item.on_paint = [fill, stroke](Widget const& self, DrawList& out) { out.rectangle(self.bounds, fill, 6.F, stroke); };
    return parent.add(std::move(item));
}

void panel_sample(Gallery& gallery, Widget& parent, GalleryDockSample& panel, float width) {
    gallery.button(parent, "dock.increment", {5.F, 6.F, std::max(0.F, width - 10.F), 28.F}, L"Increment", [&gallery, &panel] {
        ++panel.activations;
        gallery.invalidate();
    });
    auto& count = gallery.label(parent, "dock.count", {8.F, 37.F, width - 16.F, 25.F}, std::format(L"Activations  {}", panel.activations));
    count.value = std::to_wstring(panel.activations);
}

struct Examples {
    GalleryExampleHost host;

    unsigned     activations = 0;
    bool         checked = false;
    bool         expanded = true;
    std::wstring text = L"Select this text";
    std::wstring number = L"0.5";
    std::wstring number_error;
    float        slider = .5F;
    std::wstring menu_result = L"No action chosen";
    bool         dialog = false;
    std::wstring dialog_result = L"No response";
    std::wstring drop_result = L"Ready";
    PointerDrag  drag;
    int          hovered_drop = 0;
    float        list_offset = 0.F;
    Dock         dock = Dock::Left;
    DockTabDrag  dock_drag;
    std::wstring dock_status = L"Docked left";
    std::size_t  active_tab = 0;
    float        scale = 1.F;

    ToggleState            mixed = ToggleState::Mixed;
    CollectionView         list_model, table;
    Selection<std::size_t> list_selection;
    float                  table_offset = 0.F;

    bool cancelling = false;
    bool known_progress = true;

    void inspection(Gallery& g, Widget& body) {
        auto const       width = std::min(body.placement.width, 500.F);
        std::array const fields{InspectionField{"target", L"Output", L"Courtyard / Lighting"},
                                InspectionField{"size", L"Resolution", L"2048 × 2048"}};
        auto const&      style = g.style();
        float const      props = property_inspector_height(style, fields.size());
        property_inspector(body, "inspection.properties", {0, 0, width, props}, style, fields);
        comparison_row(body, "inspection.quality", {0, props + 4.F, width, 30.F}, style, L"Quality", L"Draft", L"Final");
        task_progress(
            body, "inspection.task", {0, props + 46.F, width, 34.F}, style, L"Baking light maps",
            known_progress ? std::optional{.65F} : std::nullopt,
            [this, &g] {
                cancelling = true;
                g.invalidate();
            },
            cancelling);
        g.button(body, "inspection.mode", {0, 148.F, 155.F, 28.F}, known_progress ? L"Hide percentage" : L"Show percentage", [this, &g] {
            known_progress = !known_progress;
            g.invalidate();
        });
        g.button(
            body, "inspection.restart", {163.F, 148.F, 90.F, 28.F}, L"Restart",
            [this, &g] {
                cancelling = false;
                g.invalidate();
            },
            {}, cancelling);
    }

    void actions(Gallery& g, Widget& body) {
        auto const width = std::min(body.placement.width, 420.F);
        auto&      row = body.add(control_widget("actions.row", Role::Group, {0.F, 0.F, width, 30.F}, L"Button variants"));
        row.layout = Layout::Row;
        row.gap = 6.F;
        auto activate = [this, &g] {
            ++activations;
            g.invalidate();
        };
        g.button(row, "actions.default", {0.F, 0.F, 105.F, 28.F}, L"Default", activate);
        g.button(row, "actions.primary", {0.F, 0.F, 105.F, 28.F}, L"Primary", activate, {.active = true});
        g.button(row, "actions.disabled", {0.F, 0.F, 105.F, 28.F}, L"Disabled", activate, {}, false);
        g.button(row, "actions.icon", {0.F, 0.F, 31.F, 28.F}, L"Icon button", activate, {.quiet = true, .icon_only = true, .icon = 0xe710});
        auto& status = g.label(body, "actions.activations", {0.F, 35.F, width, 28.F}, std::format(L"Activations  {}", activations));
        status.value = std::to_wstring(activations);
        g.button(body, "actions.focus", {0.F, 71.F, 145.F, 28.F}, L"Focus default", [&g] { g.focus_next("actions.default"); });
        g.button(
            body, "actions.toggle", {0.F, 111.F, 145.F, 28.F}, L"Toggle",
            [this, &g] {
                checked = !checked;
                g.invalidate();
            },
            {}, true, Role::Toggle, checked ? L"On" : L"Off");
        g.button(body, "actions.toggle_disabled", {154.F, 111.F, 148.F, 28.F}, L"Disabled toggle", [] {}, {}, false, Role::Toggle, L"On");
        auto& tri_state = body.add(control_widget("actions.mixed", Role::Toggle, {0.F, 225.F, 175.F, 28.F}, L"Mixed selection"));
        bind_toggle(tri_state, mixed, [this, &g](ToggleState next) {
            mixed = next;
            g.invalidate();
        });
        style_button(tri_state, g.style());
        auto expand = [this, &g](bool value) {
            expanded = value;
            g.invalidate();
        };
        auto& tree = body.add(control_widget("actions.tree", Role::Tree, {0.F, 151.F, width, 93.F}, L"Disclosure tree"));
        auto& group = g.button(
            tree, "actions.disclosure", {0.F, 0.F, width, 28.F}, expanded ? L"▾  Parent" : L"▸  Parent",
            [this, expand] { expand(!expanded); }, {.quiet = true}, true, Role::TreeItem, expanded ? L"Expanded" : L"Collapsed");
        bind_disclosure(group, expanded, expand);
        if (expanded) {
            g.button(tree, "actions.child", {20.F, 30.F, width - 20.F, 28.F}, L"Child", activate, {.quiet = true}, true, Role::TreeItem);
        }
    }

    void fields(Gallery& g, Widget& body) {
        auto const w = std::min(body.placement.width, 440.F);
        g.label(body, "fields.text.label", {0.F, 0.F, w, 23.F}, L"Text");
        auto& field = body.add(control_widget("fields.text", Role::TextField, {0.F, 26.F, w, 28.F}, L"Text"));
        g.controls().bind_text(field, text, [this, &g](std::wstring value) {
            text = std::move(value);
            g.invalidate();
        });
        auto& inactive = body.add(control_widget("fields.disabled", Role::TextField, {0.F, 65.F, w, 28.F}, L"Disabled field"));
        inactive.enabled = false;
        g.controls().bind_text(inactive, L"Disabled", {});
        g.label(body, "fields.number.label", {0.F, 107.F, w, 25.F}, L"Numeric field (0–1)");
        auto& numeric = body.add(control_widget("fields.number", Role::TextField, {0.F, 134.F, w, 28.F}, L"Numeric value"));
        g.controls().bind_text(numeric, number, [this, &g](std::wstring value) {
            wchar_t*   end = nullptr;
            auto const parsed = std::wcstof(value.c_str(), &end);
            if (end == value.c_str() || *end || !std::isfinite(parsed) || parsed < 0.F || parsed > 1.F) {
                number_error = L"Enter a number between 0 and 1.";
            } else {
                number = std::move(value);
                number_error.clear();
            }
            g.invalidate();
        });
        g.label(body, "fields.error", {0.F, 163.F, w, 25.F}, number_error);
        g.label(body, "fields.slider.label", {0.F, 203.F, w, 25.F}, L"Slider");
        auto& range = body.add(control_widget("fields.slider", Role::Slider, {0.F, 231.F, w, 28.F}, L"Slider"));
        g.controls().bind_slider(range, slider, [this, &g](float value) {
            slider = value;
            g.invalidate();
        });
        auto& fixed = body.add(control_widget("fields.slider_disabled", Role::Slider, {0.F, 267.F, w, 28.F}, L"Disabled slider"));
        fixed.enabled = false;
        g.controls().bind_slider(fixed, .25F, [](float) {});
    }

    ReviewBrowser browser;
    std::string   chosen;
    bool          populated = false;

    void review(Gallery& g, Widget& body) {
        if (!populated) {
            auto const swatch = [](std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
                return std::make_shared<core::RgbaImage const>(
                    core::RgbaImage{2, 2, {red, green, blue, 255, 90, 90, 90, 255, 90, 90, 90, 255, red, green, blue, 255}});
            };
            auto targets = std::make_shared<std::vector<ReviewOption>>();
            targets->push_back({"steel", L"Brushed steel"});
            targets->push_back({"copper", L"Weathered copper"});
            targets->push_back({"slate", L"Slate"});
            browser.reset(
                {{.key = "roof",
                  .parent = "east",
                  .title = L"Roof",
                  .detail = L"Two edits to the same finish. Choose a value.",
                  .blocking = chosen.empty(),
                  .fields = {{"material", L"Material", L"Painted steel"}},
                  .previous = L"Blue",
                  .local = L"Green",
                  .incoming = L"Black",
                  .options = {{"local", L"Keep green"}, {"incoming", L"Use black"}},
                  .selected = chosen,
                  .shared_options = targets,
                  .dependencies = {"window"},
                  .before_image = swatch(62, 107, 187),
                  .after_image = swatch(14, 22, 32),
                  .technical_detail = L"East wing / Roof · Painted steel. Choose a finish or search the library for another material."},
                 {.key = "east", .title = L"East wing", .detail = L"The roof and windows share one material."},
                 {.key = "window",
                  .parent = "east",
                  .title = L"Window",
                  .detail = L"Missing texture coordinates on frame.",
                  .warning = true},
                 {.key = "west", .title = L"West wing", .detail = L"No changes."},
                 {.key = "west.roof", .parent = "west", .title = L"Roof", .detail = L"Unchanged finish."}},
                "roof");
            populated = true;
        }
        browser.build(
            body, "review", {0.F, 0.F, body.placement.width, body.placement.height}, g.controls(),
            [&g](std::string focus) {
                if (!focus.empty()) {
                    g.focus_next(std::move(focus));
                }
                g.invalidate();
            },
            [this, &g](std::string, std::string value) {
                chosen = std::move(value);
                populated = false;
                g.invalidate();
            });
    }

    void table_example(Gallery& g, Widget& body) {
        constexpr std::array        names{L"Ground", L"Camera", L"Key light", L"Backdrop"};
        constexpr std::array        types{L"Mesh", L"Camera", L"Light", L"Mesh"};
        constexpr float             row_height = 30.F;
        float const                 width = std::min(body.placement.width, 540.F);
        std::vector<CollectionItem> rows;
        for (std::size_t row = 0; row < names.size(); ++row) {
            rows.push_back({std::format("table.row.{}", row), names[row], {}});
        }
        table.update(std::move(rows), 1U, row_height, row_height * names.size(), table_offset);
        auto& header = body.add(control_widget("table.header", Role::Row, {0.F, 0.F, width, row_height}, L"Columns"));
        auto& list =
            body.add(control_widget("table.data", Role::Table, {0.F, row_height, width, row_height * names.size()}, L"Scene items"));
        std::array const columns{TableColumn{"table.name", L"Object", .6F}, TableColumn{"table.type", L"Component", .4F}};
        auto const       layout =
            bind_table(list, header, columns, static_cast<int>(names.size()), width, [&](TableColumn const& column, Rect area) {
                auto item = control_widget(column.id, Role::Header, area, column.title);
                item.text_style = g.style().role(TextRole::ControlStrong);
                item.on_paint = [color = g.theme().text, text_style = item.text_style](Widget const& self, DrawList& out) {
                    out.text(self.bounds, self.label, text_style, color);
                };
                return item;
            });
        bind_collection_navigation(list, g.event_tree(), table,
                                   [this, &g](std::size_t index, InputEvent const&) { g.focus_next(table.items()[index].id); });
        for (std::size_t index = 0; index < names.size(); ++index) {
            auto const& row = table.items()[index];
            auto&       container =
                list.add(control_widget(row.id, Role::Row, {0.F, row_height * static_cast<float>(index), width, row_height}, row.label));
            container.focusable = true;
            container.tab_stop = false;
            container.on_paint = [theme = g.theme()](Widget const& self, DrawList& out) {
                out.rectangle(self.bounds, self.focused ? theme.selection : theme.chrome, theme.control_radius,
                              self.focused ? theme.focus : theme.border);
            };
            list.semantics.grid->row_headers.push_back(row.id + ".0");
            for (int column = 0; column < 2; ++column) {
                auto bounds = layout.cell(static_cast<std::size_t>(column), 0.F, row_height);
                bounds.x += 8.F;
                bounds.width -= 8.F;
                auto& cell = g.label(container, std::format("{}.{}", row.id, column), bounds, column ? types[index] : names[index]);
                cell.role = Role::Cell;
                cell.semantics.cell = CellSemantics{list.id, static_cast<int>(index), column};
            }
        }
    }

    void open_menu(Gallery& g, Rect anchor, bool searchable) {
        auto entry = [this, &g](std::string id, std::wstring const& title, std::wstring_view keywords = {}) {
            return MenuItem{.id = std::move(id),
                            .label = title,
                            .choose =
                                [this, &g, title] {
                                    menu_result = title;
                                    g.invalidate();
                                },
                            .keywords = keywords};
        };
        g.menu().open("menus.popup", anchor,
                      {entry("menus.rename", L"Rename", L"edit name"),
                       {.id = "menus.delete", .label = L"Delete", .enabled = false},
                       {.id = "menus.arrange",
                        .label = L"Arrange",
                        .children = {entry("menus.left", L"Align left"), entry("menus.right", L"Align right")}},
                       entry("menus.inspect", L"Inspect", L"details properties")},
                      searchable);
    }

    void menus(Gallery& g, Widget& body) {
        g.button(body, "menus.open", {0.F, 0.F, 122.F, 28.F}, L"Open menu",
                 [this, &g] { open_menu(g, g.find("menus.open")->bounds, false); }, {.disclosure = chevron});
        auto& context =
            g.button(body, "menus.context", {0.F, 48.F, std::min(body.placement.width, 385.F), 32.F},
                     L"Context menu  ·  Right-click or Shift+F10", [this, &g] { open_menu(g, g.find("menus.context")->bounds, true); });
        context.on_input = [this, &g, button = std::move(context.on_input)](Widget& self, InputEvent const& event) {
            bool const keyboard = event.type == InputType::KeyDown && (event.key == 0x5d || (event.shift && event.key == 0x79));
            if (keyboard || (event.type == InputType::PointerDown && event.button == PointerButton::Right)) {
                auto const anchor = keyboard ? self.bounds : Rect{event.position.x, event.position.y, 1.F, 1.F};
                open_menu(g, anchor, true);
                return InputReply::Handled;
            }
            return button(self, event);
        };
        auto& result = g.label(body, "menus.result", {0.F, 94.F, body.placement.width, 26.F}, menu_result);
        result.value = menu_result;
        g.button(body, "modal.open", {0.F, 141.F, 160.F, 28.F}, L"Open modal dialog", [this, &g] {
            dialog = true;
            g.focus_next("modal.cancel");
        });
        auto& response = g.label(body, "modal.result", {0.F, 178.F, body.placement.width, 26.F}, dialog_result);
        response.value = dialog_result;
    }

    void modal(Gallery& g, Widget& root) {
        if (!dialog) {
            return;
        }
        auto const [width, height] = g.viewport();
        auto const w = std::min(400.F, width - 24.F);
        float constexpr h = 146.F;
        auto& surface = add_modal_dialog(root, "modal", {.width = width, .height = height}, {(width - w) * .5F, (height - h) * .5F, w, h},
                                         L"Confirm reset", g.theme());
        g.label(surface, "modal.title", {16.F, 10.F, w - 32.F, 30.F}, L"Confirm reset", true);
        g.label(surface, "modal.description", {16.F, 43.F, w - 32.F, 32.F}, L"Reset the example’s last menu choice?");
        auto finish = [this, &g](bool reset) {
            dialog = false;
            dialog_result = reset ? L"Confirmed" : L"Canceled";
            if (reset) {
                menu_result = L"No action chosen";
            }
            g.focus_next("modal.open");
        };
        g.button(surface, "modal.confirm", {w - 183.F, 99.F, 78.F, 28.F}, L"Reset", [finish] { finish(true); }, {.active = true});
        g.button(surface, "modal.cancel", {w - 94.F, 99.F, 78.F, 28.F}, L"Cancel", [finish] { finish(false); });
        surface.on_input = [finish](Widget&, InputEvent const& event) {
            if (event.type == InputType::KeyDown && event.key == 0x1b) {
                finish(false);
                return InputReply::Handled;
            }
            return InputReply::Ignored;
        };
    }

    void layouts(Gallery& g, Widget& body) {
        auto const  w = body.placement.width;
        auto const& t = g.theme();
        auto&       column = body.add(control_widget("layouts.column", Role::Group, {0.F, 0.F, w, 365.F}, L"Column"));
        column.layout = Layout::Column;
        column.gap = 8.F;
        auto& row = column.add(control_widget("layouts.row", Role::Group, {.height = 30.F}, L"Weighted row"));
        row.layout = Layout::Row;
        row.gap = 6.F;
        g.label(row, "layouts.fixed", {.width = 95.F, .height = 30.F}, L"Fixed width");
        auto& weighted = box(row, "layouts.weighted", Role::Panel, {.height = 30.F}, L"Weighted", t.selection);
        weighted.weight = 1.F;
        auto& grid = column.add(control_widget("layouts.grid", Role::Grid, {.height = 74.F}, L"Two-column grid"));
        grid.layout = Layout::Grid;
        grid.columns = 2;
        grid.gap = 6.F;
        for (int i = 1; i <= 4; ++i) {
            g.button(grid, std::format("layouts.cell.{}", i), {}, std::format(L"Grid cell {}", i), [] {}, {}, true, Role::GridItem);
        }
        auto& splitter = box(column, "layouts.splitter", Role::Splitter, {.height = 111.F}, L"Drag the divider", t.canvas);
        splitter.layout = Layout::Splitter;
        splitter.orientation = Axis::Horizontal;
        splitter.gap = 8.F;
        auto const* previous_split = g.find(splitter.id);
        splitter.splitter_fraction = previous_split ? previous_split->splitter_fraction : .49F;
        auto& first = box(splitter, "layouts.overlay", Role::Panel, {}, L"Image overlay", t.chrome);
        first.layout = Layout::Overlay;
        first.clip_children = true;
        auto& image = first.add(control_widget("layouts.image", Role::Image, {}, L"RGBA sample texture"));
        image.on_paint = [id = host.image](Widget const& self, DrawList& out) {
            out.image(self.bounds, id, {.width = 1.F, .height = 1.F});
        };
        g.label(first, "layouts.image.caption", {}, L"   Image + overlay");
        auto& second = box(splitter, "layouts.scrollview", Role::Panel, {}, L"Retained scroll view", t.chrome);
        second.layout = Layout::ScrollView;
        if (auto const* previous_scroll = g.find(second.id)) {
            second.scroll_offset = previous_scroll->scroll_offset;
        }
        for (int i = 1; i <= 9; ++i) {
            g.button(second, std::format("layouts.scroll.{}", i), {.height = 26.F}, std::format(L"ScrollView row {}", i), [] {},
                     {.quiet = true});
        }
        g.label(column, "layouts.hint", {.height = 26.F}, L"Drag the splitter. Scroll over the rows on the right.");
    }

    void lists(Gallery& g, Widget& body) {
        constexpr unsigned count = 200;
        constexpr float    viewport_height = 260.F;
        constexpr float    content_height = count * virtual_row;
        auto const         w = std::min(520.F, body.placement.width);
        auto&              frame = box(body, "lists.frame", Role::Panel, {0.F, 0.F, w, viewport_height}, L"Virtual list", g.theme().chrome);
        auto& rows = frame.add(control_widget("lists.rows", Role::Group, {3.F, 0.F, w - 20.F, viewport_height}, L"Visible rows"));
        g.controls().bind_scroll_region(rows, list_offset, content_height);
        std::vector<CollectionItem>    items;
        std::array<std::size_t, count> ids{};
        for (std::size_t i = 0; i < count; ++i) {
            ids[i] = i;
            items.push_back({std::format("lists.row.{}", i + 1), std::format(L"Item {}", i + 1), {}});
        }
        list_model.update(std::move(items), 1U, virtual_row, viewport_height, list_offset);
        auto const visible = list_model.visible(list_offset);
        rows.role = Role::List;
        rows.semantics.selection = SelectionSemantics{.selected = {}, .multiple = true};
        for (auto const id : list_selection.items()) {
            rows.semantics.selection->selected.push_back(list_model.items()[id].id);
        }
        auto choose = [this, &g, ids](std::size_t i, SelectionChange op) {
            list_selection.change(i, ids, op);
            g.invalidate();
        };
        auto show = [this, &g](std::size_t i, bool focus) {
            list_offset = list_model.reveal(i, list_offset);
            if (focus) {
                g.focus_next(list_model.items()[i].id);
            } else {
                g.invalidate();
            }
        };
        auto select = [choose](std::size_t i, Action action) {
            if (action == Action::Select || action == Action::Activate || action == Action::AddToSelection ||
                action == Action::RemoveFromSelection) {
                auto const op = action == Action::AddToSelection        ? SelectionChange::Add
                                : action == Action::RemoveFromSelection ? SelectionChange::Remove
                                                                        : SelectionChange::Replace;
                choose(i, op);
                return true;
            }
            return false;
        };
        bind_collection_navigation(rows, g.event_tree(), list_model, [show, choose](std::size_t i, InputEvent const& event) {
            show(i, true);
            if (!event.control || event.shift) {
                choose(i, event.shift ? SelectionChange::Extend : SelectionChange::Replace);
            }
        });
        bind_virtual_items(
            rows, list_model, visible,
            [this, parent = rows.id](std::size_t i) {
                auto const& item = list_model.items()[i];
                Semantics   capabilities{};
                capabilities.item = ItemSemantics{parent, list_selection.contains(i)};
                return SemanticNode{.id = item.id,
                                    .parent_id = parent,
                                    .role = Role::ListItem,
                                    .label = item.label,
                                    .value = {},
                                    .bounds = {},
                                    .enabled = true,
                                    .focused = false,
                                    .actions = {Action::Activate, Action::Focus, Action::Select, Action::AddToSelection,
                                                Action::RemoveFromSelection, Action::ScrollIntoView},
                                    .capabilities = std::move(capabilities)};
            },
            [show, select](std::size_t i, Action action) {
                if (action == Action::Focus || action == Action::ScrollIntoView) {
                    show(i, action == Action::Focus);
                    return true;
                }
                return select(i, action);
            });
        for (auto i = visible.begin; i < visible.end; ++i) {
            auto const& item = list_model.items()[i];
            bool const  current = list_selection.contains(i);
            auto&       widget = g.button(
                rows, item.id, {0.F, static_cast<float>(i) * virtual_row - list_offset, w - 20.F, 27.F}, item.label,
                [choose, i] { choose(i, SelectionChange::Replace); }, {.active = current, .quiet = true}, true, Role::ListItem);
            bind_clickable(widget, [choose, i](InputEvent const& event) {
                choose(i, event.shift ? SelectionChange::Extend : event.control ? SelectionChange::Toggle : SelectionChange::Replace);
            });
            widget.tab_stop = false;
            bind_selection_item(widget, rows.id, current, [select, i](Action action) { return select(i, action); }, true);
        }
        g.controls().add_scrollbar(frame, "lists.scrollbar", {w - 15.F, 0.F, 13.F, viewport_height}, list_offset, content_height);
        g.label(body, "lists.range", {0.F, 269.F, w, 25.F},
                std::format(L"Realized rows {}–{} of {}", visible.begin + 1, visible.end, count));
    }

    void drag_drop(Gallery& g, Widget& body) {
        auto const w = std::min(540.F, body.placement.width);
        auto&      source = g.button(body, "drop.source", {0.F, 0.F, 140.F, 31.F}, L"Drag sample", [] {});
        auto const half = w * .5F;
        auto const target_fill = [&](int target) {
            return hovered_drop == target ? (target == 1 ? g.theme().selection : g.theme().canvas) : g.theme().chrome;
        };
        box(body, "drop.valid", Role::Panel, {0.F, 54.F, half - 6.F, 106.F}, L"Accepts sample", target_fill(1),
            hovered_drop == 1 ? g.theme().live : g.theme().border);
        g.label(body, "drop.valid.label", {10.F, 61.F, half - 20.F, 30.F}, L"Accepts sample");
        box(body, "drop.invalid", Role::Panel, {half + 6.F, 54.F, half - 6.F, 106.F}, L"Rejects sample", target_fill(2),
            hovered_drop == 2 ? g.theme().warning : g.theme().border);
        g.label(body, "drop.invalid.label", {half + 16.F, 61.F, half - 20.F, 30.F}, L"Rejects sample");
        auto target = [&g](Point point) {
            auto const* viewport = g.find("gallery.scroll");
            auto const  contains = [&](std::string_view id) { return intersect(g.find(id)->bounds, viewport->bounds).contains(point); };
            return contains("drop.valid") ? 1 : contains("drop.invalid") ? 2 : 0;
        };
        bind_drop(
            source, drag, L"Sample", [target](auto, Point point) { return target(point) == 1; },
            [this, &g, target](std::optional<Point> point, bool) {
                hovered_drop = point ? target(*point) : 0;
                g.invalidate();
            },
            [this, &g](auto, Point, bool accepted) {
                drop_result = accepted ? L"Accepted" : L"Rejected";
                g.invalidate();
            });
        auto& result = g.label(body, "drop.result", {0.F, 169.F, w, 28.F}, drop_result);
        result.value = drop_result;
        g.label(body, "drop.hint", {0.F, 200.F, w, 28.F}, L"Press Escape during a drag to cancel it.");
    }

    void docking(Gallery& g, Widget& body) {
        auto const w = body.placement.width;
        auto const detached = host.detached && host.detached();
        auto&      frame = box(body, dock_frame, Role::Group, {0.F, 78.F, w, 247.F}, L"Dock layout", g.theme().canvas);
        frame.layout = Layout::DockPanel;
        frame.gap = 6.F;
        frame.padding = Insets::all(5.F);
        auto const  p = std::min(174.F, w * .45F);
        auto const& theme = g.theme();
        if (!detached) {
            auto& panel = box(frame, "dock.panel", Role::Panel, {.width = p, .height = 97.F}, L"Docked panel", theme.chrome);
            panel.dock = dock;
            panel_sample(g, panel, *host.panel, dock == Dock::Bottom ? w - 10.F : p);
        }
        auto& center = box(frame, "dock.center", Role::Panel, {}, L"Center", theme.chrome);
        g.label(center, "dock.center.label", {12.F, 9.F, w - p - 36.F, 32.F}, L"Center");
        auto& tabs = body.add(control_widget("dock.tabs", Role::TabList, {0.F, 40.F, w, 31.F}, L"Dock tabs"));
        if (detached) {
            box(tabs, std::string(gallery_dock_target), Role::Panel, {0.F, 0.F, w, 30.F}, L"Redock here", theme.selection, theme.accent);
            g.label(tabs, "dock.redock_label", {9.F, 0.F, w - 18.F, 30.F}, L"Drag the floating panel tab here to dock");
        } else {
            auto const strip = layout_tab_strip(2, active_tab, w, 82.F, 144.F, 37.F);
            auto&      tab = g.button(
                tabs, "dock.tab", {0.F, 0.F, strip.width, 29.F}, L"Sample panel",
                [this, &g] {
                    active_tab = 0;
                    g.invalidate();
                },
                {.active = active_tab == 0}, true, Role::Tab);
            if (strip.visible.end > 1) {
                g.button(
                    tabs, "dock.tab.layout", {strip.width + 5.F, 0.F, strip.width, 29.F}, L"Layout info",
                    [this, &g] {
                        active_tab = 1;
                        g.invalidate();
                    },
                    {.active = active_tab == 1}, true, Role::Tab);
            }
            auto target = [&g](Point point) -> std::optional<Dock> {
                auto const       bounds = g.find(dock_frame)->bounds;
                std::array const zones{DockDropZone{dock_sides[0], {}}, DockDropZone{dock_sides[1], {}}, DockDropZone{dock_sides[2], {}}};
                return dock_drop_target(bounds, 38.F, zones, point);
            };
            dock_drag.bind(
                tab, target, [&g] { g.invalidate(); },
                [this, &g](Dock side, Point) {
                    dock = side;
                    dock_status = side == Dock::Left ? L"Docked left" : side == Dock::Right ? L"Docked right" : L"Docked bottom";
                    g.invalidate();
                },
                [this, &g](Point point) {
                    auto const view = g.viewport();
                    if (!Rect{.width = view.width, .height = view.height}.contains(point) && host.detach) {
                        host.detach(point);
                    } else {
                        dock_status = L"No dock target";
                        g.invalidate();
                    }
                },
                [this, &g](std::optional<Point> point) {
                    auto const view = g.viewport();
                    if (host.preview_detach) {
                        host.preview_detach(point && !Rect{.width = view.width, .height = view.height}.contains(*point) ? point
                                                                                                                        : std::nullopt);
                    }
                });
            bind_tabs(tabs, g.event_tree(), active_tab == 0 ? "dock.tab" : "dock.tab.layout");
            if (auto const side = dock_drag.preview()) {
                auto& highlight =
                    box(body, "dock.preview", Role::None, dock_drop_edge(frame.placement, *side, 38.F), L"", rgb(0xca9ee6, .25F));
                highlight.enabled = false;
            }
            g.button(
                body, "dock.detach", {0.F, 332.F, 146.F, 28.F}, L"Detach window", [this] { host.detach(std::nullopt); }, {},
                static_cast<bool>(host.detach));
        }
        auto const status = detached ? L"Detached" : active_tab == 1 ? L"Left, right, and bottom docking zones" : dock_status;
        auto&      line = g.label(body, "dock.status", {0.F, 0.F, w, 30.F}, status);
        line.value = status;
        g.label(body, "dock.hint", {0.F, 369.F, w, 34.F}, L"Drag the tab to an edge or outside the Gallery window.");
    }

    void dpi(Gallery& g, Widget& body) {
        auto const w = body.placement.width;
        auto const factor = std::format(L"{:.0f}%", g.dpi() * 100.F);
        auto&      current =
            g.label(body, "dpi.native", {0.F, 0.F, w, 30.F}, std::format(L"Window DPI  {}  ({} DPI)", factor, std::lround(96.F * g.dpi())));
        current.value = factor;
        g.label(body, "dpi.hint", {0.F, 37.F, w, 38.F}, L"Move this window to a display with a different scale to check native DPI.");
        constexpr std::array factors{1.F, 1.25F, 1.5F, 2.F};
        for (std::size_t i = 0; i < factors.size(); ++i) {
            auto const next = factors[i];
            g.button(body, std::format("dpi.scale.{}", i), {static_cast<float>(i) * 70.F, 91.F, 65.F, 29.F},
                     std::format(L"{:.0f}%", next * 100.F),
                     [this, &g, next] {
                         scale = next;
                         g.invalidate();
                     },
                     {.active = scale == next});
        }
        // This is a simulated layout scale preview. It does not exercise a monitor transition.
        auto const& st = g.style();
        auto const& t = st.theme;
        auto&       sample =
            box(body, "dpi.sample", Role::Panel, {0.F, 140.F, std::min(220.F * scale, w), 79.F * scale}, L"Scaled layout sample", t.chrome);
        sample.layout = Layout::Column;
        sample.gap = st.section_gap() * scale;
        sample.padding = Insets::all(st.section_gap() * scale);
        auto& info = sample.add(control_widget("dpi.sample.label", Role::Label, {.height = 23.F * scale}, L"Layout scale preview"));
        info.value = std::format(L"{:.0f}%", scale * 100.F);
        info.text_style = st.override_role(TextRole::Body, {.em_dip = default_role_spec(TextRole::Body).em_dip * scale});
        info.on_paint = [color = t.text, text_style = info.text_style](Widget const& self, DrawList& out) {
            out.text(self.bounds, self.label, text_style, color, TextOverflow::Ellipsis);
        };
        g.button(sample, "dpi.sample.button", {.width = 125.F * scale, .height = st.control_height() * scale}, L"Sample button", [] {});
    }

    // Typography comparison. A is locked to the reference profile, B is the editable candidate. Both panes use one builder.
    struct TypeCandidate {
        std::wstring         family{};
        float                scale_pct = 100.F;
        Density              density = Density::Standard;
        std::optional<float> width{};
        unsigned             control_weight = 400U;
        unsigned             heading_weight = 600U;
        OpticalMode          optical = OpticalMode::Default;
        float                optical_points = 10.5F;
        bool operator==(TypeCandidate const&) const = default;

        [[nodiscard]] TypographyProfile profile() const {
            TypographyProfile out{};
            if (!family.empty()) {
                out.interface_families.push_back(family);
            }
            out.text_scale = scale_pct * .01F;
            out.density = density;
            out.width_axis = width;
            out.optical = optical;
            if (optical == OpticalMode::Fixed) {
                out.fixed_optical_points = optical_points;
            }
            if (control_weight != 400U) {
                out.role_override(TextRole::Control) = RoleOverride{.weight = control_weight};
            }
            if (heading_weight != 600U) {
                out.role_override(TextRole::Heading) = RoleOverride{.weight = heading_weight};
            }
            return out;
        }
    };

    struct TypePane {
        std::wstring   text = L"Zażółć gęślą jaźń";
        std::wstring   number = L"12,50";
        std::wstring   number_error{};
        ToggleState    mixed = ToggleState::Mixed;
        std::size_t    tab = 0;
        float          offset = 0.F;
        CollectionView rows{};
        std::wstring   popup_result = L"No action chosen";
    };

    TypeCandidate                  type_b{};
    std::array<TypePane, 2>        type_panes{};
    bool                           type_live = true;
    bool                           type_swapped = false;
    bool                           type_narrow = false;
    bool                           type_overlay = false;
    std::size_t                    type_visible_pane = 1;
    std::shared_ptr<UiStyle const> type_style_a{}, type_style_b{};
    TypeCandidate                  type_style_b_source{};
    std::uint64_t                  type_style_generation = 0;
    Theme                          type_theme{};

    void refresh_type_styles(Gallery& g) {
        auto const generation = font_catalog_generation();
        bool const catalog_changed = generation != type_style_generation || !(type_theme == g.theme());
        if (!type_style_a || catalog_changed) {
            type_style_a = make_shared_ui_style(g.theme(), {}, 1.F);
        }
        if (!type_style_b || catalog_changed || !(type_style_b_source == type_b)) {
            type_style_b = make_shared_ui_style(g.theme(), type_b.profile(), 1.F);
            type_style_b_source = type_b;
        }
        type_style_generation = generation;
        type_theme = g.theme();
    }

    static Widget& type_text(Widget& parent, std::string id, Rect area, std::wstring text, StyleRef style, Color color,
                             TextOverflow overflow, bool overlay, Theme const& theme) {
        auto item = control_widget(std::move(id), Role::Label, area, std::move(text));
        item.text_style = style;
        item.on_paint = [style, color, overflow, overlay, theme](Widget const& self, DrawList& out) {
            out.push_clip(self.bounds);
            out.text(self.bounds, self.label, style, color, overflow);
            out.pop_clip();
            if (!overlay) {
                return;
            }
            auto const  b = self.bounds;
            auto const  m = measure_text_metrics(self.label, b.width, {.style = style, .overflow = overflow}, b.height);
            float const top = overflow == TextOverflow::Wrap ? b.y : b.y + (b.height - m.height) * .5F;
            Color const none{.a = 0.F};
            out.rectangle(b, none, 0.F, rgb(0x81c8be, .8F));                                                         // target
            out.rectangle({b.x, top, std::min(b.width, m.width_including_trailing_whitespace), m.height}, none, 0.F, // inner
                          rgb(0xca9ee6, .8F));
            out.rectangle({b.x + m.ink_bounds.x, top + m.ink_bounds.y, m.ink_bounds.width, m.ink_bounds.height}, none, 0.F,
                          rgb(0xef9f76, .8F));                                        // ink
            out.rectangle({b.x, top + m.baseline, b.width, 1.F}, rgb(0xe5c890, .9F)); // baseline
            static_cast<void>(theme);
        };
        return parent.add(std::move(item));
    }

    void open_type_menu(Gallery& g, std::string const& prefix, TypePane& pane) {
        auto const* invoker = g.find(prefix + ".popup");
        if (!invoker) {
            return;
        }
        auto entry = [&g, &pane, prefix](std::string id, std::wstring const& title, std::wstring_view keywords = {}) {
            return MenuItem{.id = prefix + ".menu." + id,
                            .label = title,
                            .choose =
                                [&g, &pane, title] {
                                    pane.popup_result = title;
                                    g.invalidate();
                                },
                            .keywords = keywords};
        };
        g.menu().open(prefix + ".menu", invoker->bounds,
                      {entry("rename", L"Zmień nazwę · Rename", L"edit name"),
                       entry("reveal", L"Pokaż w folderze · Reveal"),
                       {.id = prefix + ".menu.delete", .label = L"Usuń · Delete", .enabled = false},
                       entry("inspect", L"Właściwości · Properties", L"details")},
                      true);
    }

    // Builds one production sample pane. Returns its content height.
    float type_pane(Gallery& g, Widget& parent, std::string const& prefix, Rect area, std::shared_ptr<UiStyle const> const& style,
                    TypePane& pane, std::wstring title) {
        auto const& st = *style;
        auto const& t = st.theme;
        auto&       group = parent.add(control_widget(prefix, Role::Group, area, std::move(title)));
        group.style = style;
        group.clip_children = true;
        float const w = area.width;
        float const gap = st.section_gap();
        float const row = st.control_height();
        float const pad = st.metrics.min_padding_y;
        bool const  overlay = type_overlay;
        float       y = 0.F;
        auto const  single_h = [&](TextRole role) { return std::ceil(st.line_height(role)) + 2.F * pad; };
        auto const  line = [&](std::string id, std::wstring text, TextRole role, Color color, TextOverflow overflow = TextOverflow::Clip) {
            float const h = overflow == TextOverflow::Wrap
                                ? std::ceil(measure_text(text, w, st.role(role), TextOverflow::Wrap).height) + pad
                                : single_h(role);
            type_text(group, prefix + "." + id, {0.F, y, w, h}, std::move(text), st.role(role), color, overflow, overlay, t);
            y += h + gap * .5F;
        };
        line("heading", L"Zażółć gęślą jaźń · Łódź", TextRole::Heading, t.text, TextOverflow::Ellipsis);
        line("digits", L"WiIl1 0O 12,50 ms", TextRole::Body, t.text);
        auto& marks = group.children.back();
        static_cast<void>(marks);
        line("marks", L"Decomposed e\u0301 \u00b7 trailing spaces   ", TextRole::Control, t.muted);
        line("bidi", L"abc \u05d0\u05d1\u05d2 123", TextRole::Body, t.text);
        line("cjk", L"\u65e5\u672c\u8a9e \u00b7 \U0001F680", TextRole::Body, t.text);
        line("caption", L"Caption · metadata 2048 × 2048", TextRole::Caption, t.muted);

        g.button(
            group, prefix + ".icon", {0.F, y, row + 4.F, row}, L"Add item", [] {}, {.quiet = true, .icon_only = true, .icon = 0xe710}, true,
            Role::Button, {}, style);
        auto& mixed = group.add(control_widget(prefix + ".mixed", Role::Toggle,
                                               {row + 12.F, y, std::max(0.F, std::min(210.F, w - row - 12.F)), row}, L"Mixed selection"));
        bind_toggle(mixed, pane.mixed, [&g, &pane](ToggleState next) {
            pane.mixed = next;
            g.invalidate();
        });
        style_button(mixed, st);
        y += row + gap;

        line("text.label", L"Name", TextRole::Control, t.muted);
        auto& field = group.add(control_widget(prefix + ".text", Role::TextField, {0.F, y, w, row}, L"Name"));
        g.controls().bind_text(
            field, pane.text,
            [&g, &pane](std::wstring value) {
                pane.text = std::move(value);
                g.invalidate();
            },
            false, style);
        y += row + gap * .5F;
        auto& disabled = group.add(control_widget(prefix + ".disabled", Role::TextField, {0.F, y, w, row}, L"Disabled field"));
        disabled.enabled = false;
        g.controls().bind_text(disabled, L"Disabled · Wyłączone", {}, false, style);
        y += row + gap * .5F;
        line("number.label", L"Duration (ms, 0–1000)", TextRole::Control, t.muted);
        auto& number = group.add(control_widget(prefix + ".number", Role::TextField, {0.F, y, std::min(w, 160.F), row}, L"Duration"));
        g.controls().bind_text(
            number, pane.number,
            [&g, &pane](std::wstring value) {
                std::wstring normalized = value;
                std::ranges::replace(normalized, L',', L'.');
                wchar_t*   end = nullptr;
                auto const parsed = std::wcstof(normalized.c_str(), &end);
                if (normalized.empty() || *end || !std::isfinite(parsed) || parsed < 0.F || parsed > 1000.F) {
                    pane.number_error = L"Enter a duration between 0 and 1000 ms.";
                } else {
                    pane.number = std::move(value);
                    pane.number_error.clear();
                }
                g.invalidate();
            },
            false, style);
        y += row + gap * .25F;
        if (!pane.number_error.empty()) {
            line("number.error", pane.number_error, TextRole::Control, t.warning, TextOverflow::Wrap);
        }
        line("path", L"Content/Environments/Courtyard/Materials/Weathered_Copper_Roof_Tiles_Variant_03.tmat", TextRole::Caption, t.muted,
             TextOverflow::Ellipsis);

        auto&                tabs = group.add(control_widget(prefix + ".tabs", Role::TabList, {0.F, y, w, row}, L"Sample tabs"));
        constexpr std::array tab_titles{L"Właściwości", L"Szczegóły", L"Historia"};
        float                tx = 0.F;
        for (std::size_t i = 0; i < tab_titles.size(); ++i) {
            float const tw = std::ceil(measure_text(tab_titles[i], 1000.F, st.role(TextRole::Control), TextOverflow::Clip).width) +
                             3.F * st.field_inset_x();
            if (tx + tw > w) {
                break;
            }
            g.button(
                tabs, std::format("{}.tab.{}", prefix, i), {tx, 0.F, tw, row}, tab_titles[i],
                [&g, &pane, i] {
                    pane.tab = i;
                    g.invalidate();
                },
                {.active = pane.tab == i}, true, Role::Tab, {}, style);
            tx += tw + 4.F;
        }
        bind_tabs(tabs, g.event_tree(), std::format("{}.tab.{}", prefix, pane.tab));
        y += row + gap;

        constexpr std::size_t row_count = 40;
        float const           rows_h = std::max(row * 4.F, 120.F);
        auto&                 frame = group.add(control_widget(prefix + ".rows", Role::List, {0.F, y, w, rows_h}, L"Virtual rows"));
        frame.clip_children = true;
        frame.on_paint = [fill = t.chrome](Widget const& self, DrawList& out) { out.rectangle(self.bounds, fill, 4.F); };
        std::vector<CollectionItem> items;
        items.reserve(row_count);
        for (std::size_t i = 0; i < row_count; ++i) {
            items.push_back({std::format("{}.row.{}", prefix, i),
                             i % 3U == 1U ? std::format(L"Łódź_{:02} · Ångström", i) : std::format(L"Asset_{:02}", i),
                             {}});
        }
        pane.rows.update(std::move(items), 1U, row, rows_h, pane.offset);
        auto const  visible = pane.rows.visible_fitting(pane.offset, st.role(TextRole::Control), 2.F * pad + 4.F);
        float const pitch = pane.rows.pitch();
        g.controls().bind_scroll_region(frame, pane.offset, pane.rows.extent());
        for (auto i = visible.begin; i < visible.end; ++i) {
            auto const& item = pane.rows.items()[i];
            auto&       button = g.button(
                frame, item.id, {0.F, pitch * static_cast<float>(i) - pane.offset, std::max(0.F, w - 4.F), pitch - 2.F}, item.label, [] {},
                {.quiet = true}, true, Role::ListItem, {}, style);
            button.target_id = item.id;
            button.tab_stop = false;
        }
        y += rows_h + gap;

        float const popup_w =
            std::min(w, std::ceil(measure_text(L"Search actions", 1000.F, st.role(TextRole::Control), TextOverflow::Clip).width) +
                            5.F * st.field_inset_x() + 16.F);
        g.button(
            group, prefix + ".popup", {0.F, y, popup_w, row}, L"Search actions",
            [this, &g, prefix, &pane] { open_type_menu(g, prefix, pane); }, {.disclosure = chevron}, true, Role::Button, {}, style);
        auto& result = type_text(group, prefix + ".popup.result", {popup_w + 8.F, y, std::max(0.F, w - popup_w - 8.F), row},
                                 pane.popup_result, st.role(TextRole::Control), t.muted, TextOverflow::Ellipsis, overlay, t);
        result.value = pane.popup_result;
        y += row + gap;
        line("warning",
             L"Ostrzeżenie: the selected material uses a texture that is missing mip levels. Wrapped warnings keep their full text.",
             TextRole::Control, t.warning, TextOverflow::Wrap);
        group.placement.height = std::max(area.height, y);
        return y;
    }

    void typography(Gallery& g, Widget& body) {
        refresh_type_styles(g);
        auto const& st = g.style();
        auto const& t = st.theme;
        float const w = body.placement.width;
        float const row = st.control_height();
        float const gap = st.section_gap();
        float       y = 0.F;
        auto const  measure_button = [&](std::wstring_view text) {
            return std::ceil(measure_text(text, 1000.F, st.role(TextRole::Control), TextOverflow::Clip).width) + 3.F * st.field_inset_x();
        };
        // Controls stay outside the styled subtree and use the Gallery style.
        auto const choice_row = [&](std::string id, std::wstring caption, auto const& options, auto selected, auto apply,
                                    bool enabled = true) {
            float const label_w = std::min(120.F, w * .3F);
            g.label(body, id + ".label", {0.F, y, label_w, row}, std::move(caption));
            auto& group = body.add(control_widget(id, Role::Group, {label_w, y, std::max(0.F, w - label_w), row}, L""));
            float x = 0.F;
            for (std::size_t i = 0; i < options.size(); ++i) {
                auto const& [title, value] = options[i];
                float const bw = measure_button(title);
                g.button(
                    group, std::format("{}.{}", id, i), {x, 0.F, bw, row}, title,
                    [this, &g, apply, value] {
                        apply(value);
                        g.invalidate();
                    },
                    {.active = selected == value}, enabled);
                x += bw + 4.F;
            }
            y += row + 4.F;
        };

        std::vector<std::pair<std::wstring, std::wstring>> families{{L"Segoe UI", L""}};
        auto const                                         sf = detect_installed_sf_family();
        families.emplace_back(sf ? *sf : std::wstring(L"SF (unavailable)"), sf ? *sf : std::wstring(L"SF Pro"));
        if (has_installed_family(L"Segoe UI Variable Text")) {
            families.emplace_back(L"Segoe UI Variable", L"Segoe UI Variable Text");
        }
        choice_row("type.family", L"Family", families, type_b.family, [this](std::wstring const& f) { type_b.family = f; });
        auto const&  control_b = *type_style_b->role(TextRole::Control);
        std::wstring family_status =
            std::format(L"B uses {} ({})", control_b.effective_family,
                        control_b.family_model == FamilyModel::Typographic ? L"typographic" : L"weight/stretch/style");
        if (!sf) {
            family_status += L" · No SF family is installed. This is not an SF comparison.";
        }
        if (control_b.used_fallback_family && !type_b.family.empty()) {
            family_status += std::format(L" · Requested {} is unavailable, using fallback.", type_b.family);
        }
        if (!control_b.diagnostic.empty()) {
            family_status += L" · " + control_b.diagnostic;
        }
        float const status_h = std::ceil(measure_text(family_status, w, st.role(TextRole::Body), TextOverflow::Wrap).height) + 4.F;
        auto&       status = g.label(body, "type.family.status", {0.F, y, w, status_h}, family_status);
        status.value = control_b.effective_family;
        y += status_h + 4.F;

        std::array const scales{std::pair{std::wstring(L"90%"), 90.F}, std::pair{std::wstring(L"96%"), 96.F},
                                std::pair{std::wstring(L"100%"), 100.F}, std::pair{std::wstring(L"110%"), 110.F},
                                std::pair{std::wstring(L"125%"), 125.F}};
        choice_row("type.scale", L"Text scale", scales, type_b.scale_pct, [this](float v) { type_b.scale_pct = v; });

        auto const*      wdth = control_b.find_axis(axis_tag_wdth);
        bool const       width_available = wdth && wdth->variable();
        std::array const widths{std::pair{std::wstring(L"Default"), std::optional<float>{}},
                                std::pair{std::wstring(L"97"), std::optional{97.F}}, std::pair{std::wstring(L"90"), std::optional{90.F}}};
        choice_row(
            "type.width", width_available ? L"Width" : L"Width (no wdth)", widths, type_b.width,
            [this](std::optional<float> v) { type_b.width = v; }, width_available);

        std::array const weights{std::pair{std::wstring(L"Control 400"), 400U}, std::pair{std::wstring(L"Control 375"), 375U},
                                 std::pair{std::wstring(L"Control 450"), 450U}};
        choice_row("type.weight", L"Weight", weights, type_b.control_weight, [this](unsigned v) { type_b.control_weight = v; });

        std::array const opticals{std::pair{std::wstring(L"Default"), OpticalMode::Default},
                                  std::pair{std::wstring(L"Auto"), OpticalMode::Auto},
                                  std::pair{std::wstring(L"Fixed 10.5 pt"), OpticalMode::Fixed}};
        choice_row("type.optical", L"Optical size", opticals, type_b.optical, [this](OpticalMode v) { type_b.optical = v; });

        std::array const densities{std::pair{std::wstring(L"Compact"), Density::Compact},
                                   std::pair{std::wstring(L"Standard"), Density::Standard},
                                   std::pair{std::wstring(L"Comfortable"), Density::Comfortable}};
        choice_row("type.density", L"Density", densities, type_b.density, [this](Density v) { type_b.density = v; });

        // Actions row.
        {
            auto& actions = body.add(control_widget("type.actions", Role::Group, {0.F, y, w, row}, L"Comparison actions"));
            float x = 0.F;
            auto  action = [&](std::string id, std::wstring title, std::function<void()> invoke, bool active = false) {
                float const bw = measure_button(title);
                g.button(actions, std::move(id), {x, 0.F, bw, row}, std::move(title), std::move(invoke), {.active = active});
                x += bw + 4.F;
            };
            action("type.reset", L"Reset B", [this, &g] {
                type_b = {};
                g.invalidate();
            });
            action("type.swap", L"Swap", [this, &g] {
                type_swapped = !type_swapped;
                type_visible_pane = 1U - type_visible_pane;
                g.invalidate();
            });
            action(
                "type.live", type_live ? L"B live (Ctrl+Shift+M)" : L"B shows A (Ctrl+Shift+M)",
                [this, &g] {
                    type_live = !type_live;
                    g.invalidate();
                },
                type_live);
            action(
                "type.overlay", L"Geometry overlay",
                [this, &g] {
                    type_overlay = !type_overlay;
                    g.invalidate();
                },
                type_overlay);
            action(
                "type.narrow", L"Single pane",
                [this, &g] {
                    type_narrow = !type_narrow;
                    g.invalidate();
                },
                type_narrow);
            y += row + gap;
        }

        // Optical specimen strip reads actual DirectWrite run coordinates.
        {
            std::wstring previous_axes;
            for (float const em : {12.F, 13.F, 14.F, 15.F, 18.F, 24.F}) {
                auto const   style = type_style_b->override_role(TextRole::Body, {.em_dip = em});
                auto const   runs = inspect_text_runs(L"Hamburgefonstiv", {2000.F, 200.F}, {.style = style});
                std::wstring axes;
                std::wstring face;
                if (!runs.empty()) {
                    face = runs.front().family_name + L" " + runs.front().face_name;
                    for (auto const& axis : runs.front().actual_axes) {
                        axes += std::format(L"{} {:.2f} ", format_axis_tag_wide(axis.tag), axis.value);
                    }
                }
                bool const   identical = !previous_axes.empty() && axes == previous_axes;
                std::wstring info =
                    std::format(L"{:.4g} DIP · {:.2f} pt ref · {} · {}{}", style->effective_em_dip, style->reference_optical_points, face,
                                axes.empty() ? std::wstring(L"static") : axes, identical ? L" · same instance" : L"");
                previous_axes = axes;
                float const h = std::ceil(st.line_height(TextRole::Caption)) + 4.F;
                float const sample_h = std::ceil(role_line_height(style)) + 2.F;
                type_text(body, std::format("type.optical.specimen.{}", static_cast<int>(em)), {0.F, y, w * .45F, sample_h},
                          L"Hamburgefonstiv", style, t.text, TextOverflow::Clip, false, t);
                auto& meta = type_text(body, std::format("type.optical.info.{}", static_cast<int>(em)),
                                       {w * .45F + 8.F, y, w * .55F - 8.F, sample_h}, info, st.role(TextRole::Caption), t.muted,
                                       TextOverflow::Ellipsis, false, t);
                meta.value = axes;
                y += std::max(h, sample_h);
            }
            y += gap;
        }

        // Actual glyph-run inspection for the candidate Control role.
        {
            auto const runs =
                inspect_text_runs(L"Zażółć gęślą jaźń · 日本語 🚀", {2000.F, 200.F}, {.style = type_style_b->role(TextRole::Control)});
            std::wstring summary = L"B runs: ";
            std::size_t  fallback = 0;
            for (auto const& run : runs) {
                fallback += run.fallback_family ? 1U : 0U;
                summary +=
                    std::format(L"[{} {}{}{} · {} glyphs · {:.1f} DIP{}] ", run.family_name, run.face_name,
                                run.simulated_bold ? L" (simulated bold)" : L"", run.fallback_family ? L" fallback" : L"", run.glyph_count,
                                run.advance_width, run.missing_glyphs ? std::format(L" · {} missing", run.missing_glyphs) : std::wstring{});
            }
            summary += std::format(L"· fallback runs {}", fallback);
            if (!control_b.adjustments.empty()) {
                summary += L" · adjusted:";
                for (auto const& adjustment : control_b.adjustments) {
                    summary += std::format(L" {} {:.1f}→{:.1f}{}", format_axis_tag_wide(adjustment.tag), adjustment.requested,
                                           adjustment.effective,
                                           adjustment.kind == AxisAdjustmentKind::InactiveUnsupported ? L" (inactive)" : L"");
                }
            }
            if (control_b.weight_approximated) {
                summary += std::format(L" · weight {} approximated by {}", control_b.requested_weight, control_b.effective_weight);
            }
            float const h = std::ceil(measure_text(summary, w, st.role(TextRole::Caption), TextOverflow::Wrap).height) + 4.F;
            auto&       info =
                type_text(body, "type.runs", {0.F, y, w, h}, summary, st.role(TextRole::Caption), t.muted, TextOverflow::Wrap, false, t);
            info.value = std::to_wstring(runs.size());
            y += h + gap;
        }

        constexpr float min_pane = 300.F;
        bool const      single = type_narrow || w < 2.F * min_pane + gap;
        auto const      b_style = type_live ? type_style_b : type_style_a;
        if (single) {
            auto& pick = body.add(control_widget("type.pane", Role::TabList, {0.F, y, w, row}, L"Visible pane"));
            float x = 0.F;
            for (std::size_t i = 0; i < 2; ++i) {
                std::wstring title = i == 0 ? L"A · Reference" : L"B · Candidate";
                float const  bw = measure_button(title);
                g.button(
                    pick, i == 0 ? "type.pane.a" : "type.pane.b", {x, 0.F, bw, row}, std::move(title),
                    [this, &g, i] {
                        type_visible_pane = i;
                        g.invalidate();
                    },
                    {.active = type_visible_pane == i}, true, Role::Tab);
                x += bw + 4.F;
            }
            bind_tabs(pick, g.event_tree(), type_visible_pane == 0 ? "type.pane.a" : "type.pane.b");
            y += row + gap;
            float const h = type_visible_pane == 0
                                ? type_pane(g, body, "type.a", {0.F, y, w, 0.F}, type_style_a, type_panes[0], L"Reference A")
                                : type_pane(g, body, "type.b", {0.F, y, w, 0.F}, b_style, type_panes[1], L"Candidate B");
            y += h;
        } else {
            float const pane_w = (w - gap) * .5F;
            float const left = 0.F, right = pane_w + gap;
            float const ax = type_swapped ? right : left, bx = type_swapped ? left : right;
            float const ha = type_pane(g, body, "type.a", {ax, y, pane_w, 0.F}, type_style_a, type_panes[0], L"Reference A");
            float const hb = type_pane(g, body, "type.b", {bx, y, pane_w, 0.F}, b_style, type_panes[1], L"Candidate B");
            y += std::max(ha, hb);
        }
        if (type_overlay) {
            if (auto caret = g.controls().text_caret()) {
                auto& marker = body.add(control_widget("type.caret.overlay", Role::None, {0.F, 0.F, 0.F, 0.F}));
                marker.enabled = false;
                marker.on_paint = [rect = *caret](Widget const&, DrawList& out) {
                    out.rectangle({rect.x - 1.F, rect.y, rect.width + 2.F, rect.height}, Color{.a = 0.F}, 0.F, rgb(0xe78284));
                };
            }
        }
        static_cast<void>(y);
    }

    bool typography_shortcut(Gallery& g, InputEvent const& event) {
        if (event.type == InputType::KeyDown && event.control && event.shift && !event.alt && event.key == 'M') {
            if (!event.repeat) {
                type_live = !type_live;
                // Rebuilding keeps stable IDs, so an active edit survives the style change without commit or blur.
                g.invalidate();
            }
            return true;
        }
        return false;
    }
};
} // namespace

void register_gallery_examples(Gallery& gallery, GalleryExampleHost host) {
    if (!host.panel) {
        host.panel = std::make_shared<GalleryDockSample>();
    }
    auto examples = std::make_shared<Examples>();
    examples->host = std::move(host);
    auto add = [&](std::string_view id, std::wstring_view title, std::wstring_view coverage, float height, auto build,
                   void (Examples::*overlay)(Gallery&, Widget&) = nullptr) {
        GalleryStory story{.id = std::string(id),
                           .title = std::wstring(title),
                           .coverage = std::wstring(coverage),
                           .minimum_height = height,
                           .build = [examples, build](Gallery& g, Widget& body) { ((*examples).*build)(g, body); }};
        if (overlay) {
            story.overlay = [examples, overlay](Gallery& g, Widget& root) { ((*examples).*overlay)(g, root); };
        }
        gallery.add(std::move(story));
    };
    add("actions", L"Buttons & disclosure", L"Default, focused, disabled, mixed, icon, toggle, tree and disclosure", 260.F,
        &Examples::actions);
    add("fields", L"Fields & sliders", L"Text, clipboard, IME, numeric validation, slider and disabled fields", 300.F, &Examples::fields);
    add("menus", L"Menus & dialogs", L"Dropdown, context, search, submenu, disabled items and modal focus", 219.F, &Examples::menus,
        &Examples::modal);
    add("layouts", L"Layout & images", L"Absolute, row, column, grid, overlay, image, ScrollView and splitter", 281.F, &Examples::layouts);
    add("lists", L"Scrolling & lists", L"Virtual rows, wheel, scrollbar thumb and keyboard actions", 303.F, &Examples::lists);
    add("drop", L"Drag & drop", L"Pointer capture, valid and invalid targets, release and cancellation", 234.F, &Examples::drag_drop);
    add("docking", L"Docking & windows", L"DockPanel, tabs, edge targets, native detach and cross-window tab docking", 410.F,
        &Examples::docking);
    add("review", L"Review browser", L"Hierarchy, searchable diagnostics, resizable panes and choices", 364.F, &Examples::review);
    add("table", L"Table & headers", L"Rows, columns, table navigation and semantic headers", 165.F, &Examples::table_example);
    add("inspection", L"Inspection & progress", L"Property inspector, comparison row, task progress and cancellation", 186.F,
        &Examples::inspection);
    add("dpi", L"DPI & scaling", L"Per-monitor DPI and selectable layout scaling", 308.F, &Examples::dpi);
    gallery.add({.id = "typography",
                 .title = L"Typography & density",
                 .coverage = L"Reference A and candidate B styles, family, scale, width, weight, optical size, density and glyph runs",
                 .minimum_height = 900.F,
                 .build = [examples](Gallery& g, Widget& body) { examples->typography(g, body); },
                 .shortcut = [examples](Gallery& g, InputEvent const& event) { return examples->typography_shortcut(g, event); }});
}

void register_detached_gallery_panel(Gallery& gallery, std::shared_ptr<GalleryDockSample> panel, std::function<void()> dock,
                                     std::function<bool(Point)> dock_target, std::function<void(std::optional<Point>)> preview) {
    gallery.add({.id = "panel",
                 .title = L"Sample panel",
                 .coverage = L"Floating tab drag and keyboard docking",
                 .minimum_height = 155.F,
                 .build = [panel = std::move(panel), dock = std::move(dock), dock_target = std::move(dock_target),
                           preview = std::move(preview), drag = std::make_shared<DockTabDrag>()](Gallery& g, Widget& body) {
                     auto const w = body.placement.width;
                     auto&      tabs = body.add(control_widget("dock.tabs", Role::TabList, {0.F, 0.F, w, 31.F}, L"Dock tabs"));
                     auto&      tab =
                         g.button(tabs, "dock.tab", {0.F, 0.F, 144.F, 29.F}, L"Sample panel", [] {}, {.active = true}, true, Role::Tab);
                     tab.semantics.help = L"Drag to the Gallery dock target or press Ctrl+Shift+D";
                     auto const input = std::move(tab.on_input);
                     tab.on_input = [input, dock](Widget& self, InputEvent const& event) {
                         if (event.type == InputType::KeyDown && event.control && event.shift && !event.alt && event.key == 'D') {
                             if (!event.repeat) {
                                 dock();
                             }
                             return InputReply::Handled;
                         }
                         return input ? input(self, event) : InputReply::Ignored;
                     };
                     drag->bind(
                         tab,
                         [dock_target](Point point) -> std::optional<Dock> {
                             return dock_target(point) ? std::optional(Dock::Fill) : std::nullopt;
                         },
                         [&g] { g.invalidate(); }, [dock](Dock, Point) { dock(); }, [](Point) {}, preview);
                     bind_tabs(tabs, g.event_tree(), "dock.tab");
                     auto& content = body.add(control_widget("dock.content", Role::Panel, {0.F, 37.F, w, 100.F}, L"Sample panel content"));
                     panel_sample(g, content, *panel, w);
                 }});
    gallery.select("panel");
}
} // namespace tajs::ui
