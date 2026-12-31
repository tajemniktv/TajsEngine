#include "engine/ui/controls/popup_menu.h"
#include "engine/ui/controls/containers.h"

#include <algorithm>
#include <cwctype>
#include <format>
#include <utility>

namespace tajs::ui {
namespace {
constexpr auto search_field = "menu.search";
constexpr auto back_entry = "menu.group.back";
// InputEvent uses the platform virtual-key codes.
constexpr std::uint32_t enter = 0x0d, escape = 0x1b, end_key = 0x23, home = 0x24, up = 0x26, down = 0x28;

void group_entries(std::vector<MenuItem>& entries) {
    auto before = [](MenuItem const& a, MenuItem const& b) {
        return a.starred != b.starred ? a.starred : a.section_order < b.section_order;
    };
    if (!std::ranges::is_sorted(entries, before)) {
        std::stable_sort(entries.begin(), entries.end(), before);
    }
}
std::wstring_view section(MenuItem const& item) { return item.starred ? L"Starred" : item.section; }
bool begins_section(MenuItem const& item, std::wstring_view& prior) {
    auto const current = section(item);
    auto const previous = std::exchange(prior, current);
    return !current.empty() && current != previous;
}
float menu_row_height(UiStyle const& style) { return style.control_height(); }
float menu_height_limit(UiStyle const& style, std::size_t preferred_rows) {
    return std::max(360.F, menu_row_height(style) * static_cast<float>(preferred_rows));
}
float menu_preview_row_height(UiStyle const& style) { return std::max(52.F, style.control_height() + 24.F); }
float menu_heading_height(UiStyle const& style) {
    return std::max(23.F, std::ceil(style.line_height(TextRole::Caption) + 2.F * style.metrics.min_padding_y));
}
float item_height(MenuItem const& item, UiStyle const& style) {
    return item.thumbnail ? menu_preview_row_height(style) : menu_row_height(style);
}

bool contains_word(std::wstring_view value, std::wstring_view word) {
    return std::ranges::search(value, word, [](wchar_t first, wchar_t second) {
               return std::towlower(first) == std::towlower(second);
           }).begin() != value.end();
}
} // namespace

PopupMenu::PopupMenu(Tree& tree, Controls& controls, std::string& pending_focus, std::function<void()> invalidate)
    : tree_(tree), controls_(controls), pending_focus_(pending_focus), invalidate_(std::move(invalidate)) {}

void PopupMenu::open(std::string id, Rect anchor, std::vector<MenuItem> entries, bool searchable, std::function<void()> on_close,
                     std::size_t preferred_rows) {
    if (!open()) {
        auto const* invoker = tree_.focused();
        invoker_ = invoker ? invoker->id : std::string{};
    }
    id_ = std::move(id);
    anchor_ = anchor;
    entries_ = std::move(entries);
    group_entries(entries_);
    searchable_ = searchable;
    preferred_rows_ = preferred_rows;
    on_close_ = std::move(on_close);
    ancestors_.clear();
    reset_search();
    if (searchable_) {
        pending_focus_ = search_field;
    } else {
        focus_first();
    }
    invalidate_();
}

void PopupMenu::close() {
    if (!open()) {
        return;
    }
    if (controls_.editing(search_field)) {
        controls_.finish_edit(true);
    }
    entries_.clear();
    ancestors_.clear();
    id_.clear();
    pending_focus_ = std::exchange(invoker_, {});
    if (auto closed = std::exchange(on_close_, {})) {
        closed();
    }
    invalidate_();
}

void PopupMenu::reset_search() {
    if (controls_.editing(search_field)) {
        controls_.finish_edit(true);
    }
    search_.clear();
    offset_ = 0.0F;
}

void PopupMenu::focus_first() {
    auto const entry = std::ranges::find(entries_, true, &MenuItem::enabled);
    pending_focus_ = entry != entries_.end() ? entry->id : std::string{};
}

void PopupMenu::back() {
    if (ancestors_.empty()) {
        close();
        return;
    }
    entries_ = std::move(ancestors_.back());
    ancestors_.pop_back();
    reset_search();
    focus_first();
    invalidate_();
}

void PopupMenu::select(MenuItem item) {
    if (item.id == back_entry) {
        back();
    } else if (!item.children.empty()) {
        ancestors_.push_back(std::move(entries_));
        entries_ = std::move(item.children);
        auto const first = std::ranges::find(entries_, true, &MenuItem::enabled);
        pending_focus_ = first != entries_.end() ? first->id : back_entry;
        entries_.insert(entries_.begin(), {.id = back_entry, .label = L"Back to " + item.label + L" menu"});
        reset_search();
        invalidate_();
    } else {
        close();
        if (item.choose) {
            item.choose();
        }
    }
}

bool PopupMenu::matches(MenuItem const& item) const {
    std::wstring_view search = search_;
    while (!search.empty()) {
        auto const start = search.find_first_not_of(L" \t");
        if (start == std::wstring_view::npos) {
            break;
        }
        search.remove_prefix(start);
        auto const end = search.find_first_of(L" \t");
        auto const word = search.substr(0, end);
        if (!contains_word(item.label, word) && !contains_word(item.keywords, word) && !contains_word(item.tooltip, word) &&
            !contains_word(item.section, word) && !contains_word(section(item), word)) {
            return false;
        }
        if (end == std::wstring_view::npos) {
            break;
        }
        search.remove_prefix(end);
    }
    return true;
}

void PopupMenu::build(Widget& root, Size viewport_size, StyleEntry const& style_entry) {
    if (!open()) {
        return;
    }
    auto backdrop = control_widget("menu.backdrop", Role::None, {.width = viewport_size.width, .height = viewport_size.height});
    backdrop.block_input = true;
    backdrop.on_input = [this](Widget&, InputEvent const& event) {
        if (event.type == InputType::PointerDown) {
            close();
        }
        return InputReply::Handled;
    };
    root.add(std::move(backdrop));
    auto const&  ui_style = controls_.style();
    auto const&  theme = ui_style.theme;
    float const  row_height = menu_row_height(ui_style);
    float const  heading_height = menu_heading_height(ui_style);
    float const  search_height = ui_style.inspector_row_height();
    auto const   control_style = ui_style.role(TextRole::Control);
    auto const   caption_style = ui_style.role(TextRole::Caption);
    auto const   body_style = ui_style.role(TextRole::Body);
    RoleOverride star_over{.em_dip = 16.F};
    auto const   star_style = ui_style.override_role(TextRole::Body, star_over);

    std::vector<MenuItem const*> visible;
    std::wstring_view            prior;
    float                        content = 0.0F;
    for (auto const& item : entries_) {
        if (matches(item)) {
            visible.push_back(&item);
            content += item_height(item, ui_style) + (begins_section(item, prior) ? heading_height : 0.F);
        }
    }
    auto const width = std::min(330.0F, viewport_size.width - 14.0F);
    auto const filter_height = searchable_ ? search_height + 5.0F : 0.0F;
    content = std::max(row_height, content);
    auto const shown = std::min(
        {menu_height_limit(ui_style, preferred_rows_), content, std::max(row_height, viewport_size.height - filter_height - 24.0F)});
    auto const height = shown + filter_height + 10.0F;
    auto const x = std::clamp(anchor_.x, 7.0F, std::max(7.0F, viewport_size.width - width - 7.0F));
    auto const y = std::clamp(anchor_.bottom(), 7.0F, std::max(7.0F, viewport_size.height - height - 7.0F));
    auto&      popup = root.add(control_widget(id_, Role::Menu, {.x = x, .y = y, .width = width, .height = height}, L"Commands"));
    popup.block_input = true;
    popup.trap_focus = true;
    popup.on_paint = [fill = theme.panel, border = theme.border](Widget const& self, DrawList& out) {
        out.rectangle(self.bounds, fill, 9.0F, border);
    };
    if (searchable_) {
        auto search = control_widget(search_field, Role::TextField, {.x = 6.0F, .y = 5.0F, .width = width - 12.0F, .height = search_height},
                                     L"Search commands");
        controls_.bind_text(
            search, search_,
            [this](std::wstring value) {
                search_ = std::move(value);
                offset_ = 0.0F;
                invalidate_();
            },
            true);
        popup.add(std::move(search));
    }
    Rect const body{.x = 6.0F, .y = 5.0F + filter_height, .width = width - 12.0F, .height = shown};
    auto&      list = popup.add(control_widget("menu.items", Role::Panel, body, L"Commands"));
    controls_.bind_scroll_region(list, offset_, content);
    if (visible.empty()) {
        auto& label = list.add(
            control_widget("menu.empty", Role::Label, {.x = 5.0F, .width = body.width - 10.0F, .height = row_height}, L"No matches"));
        label.on_paint = [color = theme.muted, control_style](Widget const& self, DrawList& out) {
            out.text(self.bounds, self.label, control_style, color);
        };
    }
    prior = {};
    float next_y = -offset_;
    for (auto const* candidate : visible) {
        auto const& entry = *candidate;
        if (begins_section(entry, prior)) {
            if (next_y < shown && next_y + heading_height > 0) {
                auto& heading = list.add(control_widget(entry.id + ".section", Role::Label,
                                                        {.x = 5.F, .y = next_y, .width = body.width - 18.F, .height = heading_height},
                                                        std::wstring(prior)));
                heading.on_paint = [theme, caption_style](Widget const& self, DrawList& out) {
                    out.text(self.bounds, self.label, caption_style, theme.accent);
                };
            }
            next_y += heading_height;
        }
        auto const y = next_y;
        auto const height = item_height(entry, ui_style);
        next_y += height;
        if (y >= shown) {
            break;
        }
        if (next_y <= 0.0F) {
            continue;
        }
        auto title = entry.label;
        if (!entry.children.empty()) {
            title += L"  ›";
        }
        if (entry.shortcut) {
            title += std::format(L"  [{}{}]", entry.shortcut_shift ? L"Shift+" : L"", entry.shortcut);
        }
        float const star_width = entry.set_starred ? 27.F : 0.F;
        if (entry.set_starred) {
            auto star = control_widget(entry.id + ".star", Role::Button, {.y = y, .width = star_width, .height = height - 2.F},
                                       (entry.starred ? L"Unstar " : L"Star ") + entry.label);
            bind_button(star, [this, id = entry.id] {
                auto item = std::ranges::find(entries_, id, &MenuItem::id);
                if (item == entries_.end() || !item->set_starred) {
                    return;
                }
                item->starred = !item->starred;
                auto       notify = item->set_starred;
                bool const starred = item->starred;
                group_entries(entries_);
                offset_ = 0.F;
                notify(starred);
                invalidate_();
            });
            star.on_paint = [theme, star_style, starred = entry.starred](Widget const& self, DrawList& out) {
                if (self.focused || self.hovered) {
                    out.rectangle(self.bounds, theme.selection, 5.F, theme.accent);
                }
                out.text(self.bounds, starred ? L"\u2605" : L"\u2606", star_style, starred ? theme.accent : theme.muted);
            };
            list.add(std::move(star));
        }
        auto row =
            control_widget(entry.id, Role::MenuItem,
                           {.x = star_width, .y = y, .width = body.width - 13.0F - star_width, .height = height - 2.0F}, std::move(title));
        row.enabled = entry.enabled;
        row.target_id = entry.target_id;
        bind_button(row, [this, entry] { select(entry); });
        if (!entry.children.empty()) {
            bind_disclosure(row, false, [this, entry](bool expand) {
                if (expand) {
                    select(entry);
                }
            });
        } else if (entry.id == back_entry) {
            bind_disclosure(row, true, [this](bool expand) {
                if (!expand) {
                    back();
                }
            });
        }
        row.semantics.help = entry.tooltip;
        if (style_entry) {
            style_entry(row, entry);
        } else {
            row.on_paint = [theme, body_style](Widget const& item, DrawList& out) {
                if (item.focused || item.hovered) {
                    out.rectangle(item.bounds, theme.selection, 6.0F, item.focused ? theme.accent : theme.border);
                }
                out.text(item.bounds, item.label, body_style, item.enabled ? theme.text : theme.muted, TextOverflow::Ellipsis);
            };
        }
        list.add(std::move(row));
    }
    controls_.add_scrollbar(popup, "menu.scroll", {.x = width - 17.0F, .y = body.y, .width = 11.0F, .height = shown}, offset_, content);
}

bool PopupMenu::navigate(std::uint32_t key) {
    struct Match {
        MenuItem const* entry;
        float           top;
    };
    auto const&        ui_style = controls_.style();
    float const        heading_height = menu_heading_height(ui_style);
    std::vector<Match> enabled;
    std::wstring_view  prior;
    float              top = 0.0F;
    for (auto const& entry : entries_) {
        if (matches(entry)) {
            if (begins_section(entry, prior)) {
                top += heading_height;
            }
            if (entry.enabled) {
                enabled.push_back({&entry, top});
            }
            top += item_height(entry, ui_style);
        }
    }
    if (enabled.empty()) {
        return true;
    }
    auto const* focus = tree_.focused();
    auto const  current = std::ranges::find_if(enabled, [focus](Match const& item) { return focus && item.entry->id == focus->id; });
    auto        index = current == enabled.end() ? 0ULL : static_cast<std::size_t>(current - enabled.begin());
    if (key == home) {
        index = 0;
    } else if (key == end_key) {
        index = enabled.size() - 1;
    } else if (key == down && current != enabled.end()) {
        index = (index + 1) % enabled.size();
    } else if (key == up) {
        index = (index + enabled.size() - 1) % enabled.size();
    }
    auto const  chosen = enabled[index];
    auto const* list = tree_.find("menu.items");
    auto const  visible_height = list ? list->bounds.height : menu_height_limit(ui_style, preferred_rows_);
    auto const  first_visible = chosen.top + std::min(0.0F, item_height(*chosen.entry, ui_style) - visible_height);
    offset_ = std::clamp(offset_, std::max(0.0F, first_visible), chosen.top);
    pending_focus_ = chosen.entry->id;
    invalidate_();
    return true;
}

bool PopupMenu::input(InputEvent const& event) {
    if (!open() || event.type != InputType::KeyDown) {
        return false;
    }
    if (event.key == escape) {
        back();
        return true;
    }
    if (event.key == down || event.key == up || event.key == home || event.key == end_key) {
        return navigate(event.key);
    }
    auto const* focus = tree_.focused();
    if (event.key == 0x25 && !ancestors_.empty() && (!focus || focus->role != Role::TextField)) {
        back();
        return true;
    }
    if (event.key == 0x27 && focus && focus->semantics.expansion == ExpansionState::Collapsed) {
        return tree_.perform(focus->id, Action::Expand);
    }
    if (event.key == enter && searchable_ && focus && focus->id == search_field) {
        auto const entry = std::ranges::find_if(entries_, [this](MenuItem const& item) { return item.enabled && matches(item); });
        if (entry != entries_.end()) {
            select(*entry);
        }
        return true;
    }
    if (event.key >= '1' && event.key <= '9' && !event.control && !event.alt && search_.empty()) {
        auto const shortcut = event.key - '0';
        auto const entry = std::ranges::find_if(entries_, [shortcut, shift = event.shift](MenuItem const& item) {
            return item.enabled && item.shortcut == shortcut && item.shortcut_shift == shift;
        });
        if (entry != entries_.end()) {
            auto item = *entry;
            // A shortcut invokes the default action of a submenu, if present.
            if (item.choose) {
                item.children.clear();
            }
            select(std::move(item));
            return true;
        }
    }
    return false;
}
} // namespace tajs::ui
