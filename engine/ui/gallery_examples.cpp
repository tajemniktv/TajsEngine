#include "engine/ui/gallery_examples.h"
#include "engine/ui/controls/review.h"

#include "engine/ui/controls/containers.h"
#include "engine/ui/controls/collection.h"
#include "engine/ui/controls/interactions.h"
#include "engine/ui/controls/inspection.h"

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
        property_inspector(body, "inspection.properties", {0, 0, width, 52.F}, g.theme(), fields);
        comparison_row(body, "inspection.quality", {0, 56.F, width, 30.F}, g.theme(), L"Quality", L"Draft", L"Final");
        task_progress(
            body, "inspection.task", {0, 98.F, width, 34.F}, g.theme(), L"Baking light maps",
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
        style_button(tri_state, g.theme());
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
            browser.reset({{.key = "roof",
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
                            .after_image = swatch(14, 22, 32)},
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
                item.on_paint = [theme = g.theme()](Widget const& self, DrawList& out) {
                    out.text(self.bounds, self.label, theme.control_font_size, theme.text, true);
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
        auto const& t = g.theme();
        auto&       sample =
            box(body, "dpi.sample", Role::Panel, {0.F, 140.F, std::min(220.F * scale, w), 79.F * scale}, L"Scaled layout sample", t.chrome);
        sample.layout = Layout::Column;
        sample.gap = t.spacing * scale;
        sample.padding = Insets::all(t.spacing * scale);
        auto& info = sample.add(control_widget("dpi.sample.label", Role::Label, {.height = 23.F * scale}, L"Layout scale preview"));
        info.value = std::format(L"{:.0f}%", scale * 100.F);
        info.on_paint = [color = t.text, size = t.font_size * scale](Widget const& self, DrawList& out) {
            out.text(self.bounds, self.label, size, color, false, Font::Interface, TextOverflow::Ellipsis);
        };
        g.button(sample, "dpi.sample.button", {.width = 125.F * scale, .height = t.control_height * scale}, L"Sample button", [] {});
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
