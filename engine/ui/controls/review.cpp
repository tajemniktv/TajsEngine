#include "engine/ui/controls/review.h"
#include "engine/ui/text_layout.h"
#include "engine/ui/controls/interactions.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <unordered_map>
#include <utility>

namespace tajs::ui {
namespace {
float review_row_height(UiStyle const& style) noexcept { return style.control_height(); }

float review_pitch(UiStyle const& style) noexcept { return review_row_height(style) + 2.F; }

Widget& label(Widget& parent, std::string id, Rect bounds, std::wstring title, UiStyle const& style, bool heading = false) {
    auto&      widget = parent.add(control_widget(std::move(id), Role::Label, bounds, std::move(title)));
    auto const text_style = style.role(heading ? TextRole::Heading : TextRole::Control);
    widget.text_style = text_style;
    auto const color = style.theme.text;
    widget.on_paint = [text_style, color, heading](Widget const& self, DrawList& out) {
        out.push_clip(self.bounds);
        out.text(self.bounds, self.label, text_style, color, heading ? TextOverflow::Ellipsis : TextOverflow::Wrap);
        out.pop_clip();
    };
    return widget;
}

Widget& button(Widget& parent, std::string id, Rect bounds, std::wstring title, UiStyle const& style, std::function<void()> invoke,
               bool active = false, Role role = Role::Button) {
    auto& widget = parent.add(control_widget(std::move(id), role, bounds, std::move(title)));
    bind_button(widget, std::move(invoke));
    style_button(widget, style, {.active = active, .quiet = role == Role::TreeItem});
    return widget;
}

bool contains(std::wstring_view value, std::wstring_view query) {
    return std::ranges::search(value, query, [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }).begin() !=
           value.end();
}

bool matches_id(std::string_view value, std::wstring_view query) {
    return std::ranges::search(value, query, [](unsigned char a, wchar_t b) { return std::towlower(a) == std::towlower(b); }).begin() !=
           value.end();
}

// Bound paint work even when supplied a full resolution image. Emit horizontal
// runs in painter order so both software and graphics hosts can render them.
void paint_thumbnail(DrawList& out, Rect b, core::RgbaImage const& image) {
    auto const w = image.width, h = image.height;
    if (!w || !h || image.pixels.size() / 4ULL != static_cast<std::uint64_t>(w) * h || image.pixels.size() % 4U) {
        return;
    }
    float const scale = std::min(b.width / static_cast<float>(w), b.height / static_cast<float>(h));
    float const width = scale * static_cast<float>(w), height = scale * static_cast<float>(h);
    float const x0 = b.x + (b.width - width) * .5F, y0 = b.y + (b.height - height) * .5F;
    auto const  cols = std::min(48U, w), rows = std::min(48U, h);
    float const dx = width / static_cast<float>(cols), dy = height / static_cast<float>(rows);
    for (unsigned y = 0; y < rows; ++y) {
        auto const row = static_cast<std::size_t>((2 * y + 1ULL) * h / (2 * rows)) * w;
        auto       sample = [&](unsigned x) {
            auto const* px = image.pixels.data() + (row + (2 * x + 1ULL) * w / (2 * cols)) * 4;
            return rgb((static_cast<unsigned>(px[0]) << 16U) | (static_cast<unsigned>(px[1]) << 8U) | px[2],
                       static_cast<float>(px[3]) / 255.F);
        };
        for (unsigned x = 0; x < cols;) {
            auto const start = x;
            auto const tint = sample(x++);
            while (x < cols && sample(x) == tint) {
                ++x;
            }
            out.rectangle({x0 + dx * static_cast<float>(start), y0 + dy * static_cast<float>(y), dx * static_cast<float>(x - start), dy},
                          tint);
        }
    }
}
} // namespace

Widget& image_comparison(Widget& parent, std::string id, Rect bounds, UiStyle const& style, ReviewImage before, ReviewImage after) {
    auto& group = parent.add(control_widget(std::move(id), Role::Group, bounds, L"Image comparison"));
    group.clip_children = true;
    float const width = std::max(0.F, (bounds.width - 6.F) * .5F);
    float const header_h = std::max(22.F, std::ceil(style.line_height(TextRole::Control)) + 4.F);
    auto const  text_style = style.role(TextRole::Control);
    auto const  theme = style.theme;
    auto        side = [&](std::string suffix, float x, std::wstring name, ReviewImage image) {
        auto& item = group.add(control_widget(group.id + suffix, Role::Image, {x, 0.F, width, bounds.height}, std::move(name)));
        item.value = image ? std::to_wstring(image->width) + L" × " + std::to_wstring(image->height) : L"Unavailable";
        item.text_style = text_style;
        item.on_paint = [theme, text_style, header_h, image = std::move(image)](Widget const& self, DrawList& out) {
            auto const b = self.bounds;
            out.text({b.x, b.y, b.width, header_h}, self.label, text_style, theme.muted);
            Rect const area{b.x, b.y + header_h, b.width, std::max(0.F, b.height - header_h)};
            out.rectangle(area, theme.canvas);
            if (image) {
                paint_thumbnail(out, area, *image);
            } else {
                out.text(area, self.value, text_style, theme.muted);
            }
        };
    };
    side(".before", 0.F, L"Before", std::move(before));
    side(".after", width + 6.F, L"After", std::move(after));
    return group;
}

std::string ReviewBrowser::selected_key() const { return visible_.empty() ? std::string{} : entries_[visible_[selected_]].key; }

void ReviewBrowser::reset(std::vector<ReviewEntry> entries, std::string_view focus) {
    entries_ = std::move(entries);
    nodes_.assign(entries_.size(), Node{});
    model_ = {};
    roots_.clear();
    visible_.clear();
    if (focus.empty() || !index_.contains(std::string(focus))) {
        query_.clear();
        problems_only_ = false;
    }
    resize_ = {};
    top_ = 0.F;
    index_.clear();
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        index_.emplace(entries_[i].key, i);
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        auto const parent = index_.find(entries_[i].parent);
        if (entries_[i].parent.empty() || parent == index_.end()) {
            roots_.push_back(i);
        } else {
            nodes_[parent->second].children.push_back(i);
        }
    }
    auto const severity = [this](std::size_t i) { return entries_[i].blocking ? 0 : entries_[i].warning ? 1 : 2; };
    std::ranges::stable_sort(roots_, {}, severity);
    filter();
    if (!focus.empty() && std::ranges::none_of(visible_, [&](auto i) { return entries_[i].key == focus; })) {
        query_.clear();
        problems_only_ = false;
        filter();
    }
    if (!visible_.empty()) {
        auto current = std::ranges::find_if(visible_, [&](auto i) { return entries_[i].key == focus; });
        if (current == visible_.end()) {
            current = std::ranges::min_element(visible_, {}, severity);
        }
        select(static_cast<std::size_t>(current - visible_.begin()));
    }
}

void ReviewBrowser::resolve(std::string const& key, std::string const& value) {
    auto& row = entries_.at(index_.at(key));
    row.selected = value;
    row.blocking = false;
    row.warning = false;
    model_id_.clear();
    if (problems_only_) {
        follow(index_.at(key));
    }
}

void ReviewBrowser::select(std::size_t index) {
    checked_.clear();
    show_detail_ = false;
    target_query_.clear();
    matches_.clear();
    selected_ = index;
    reveal_ = true;
    detail_top_ = 0.F;
}

void ReviewBrowser::toggle(std::size_t pos) {
    auto        checked = std::move(checked_);
    auto const& row = entries_[visible_[pos]];
    if (!checked.empty() && entries_[visible_[checked.front()]].group != row.group) {
        checked.clear();
    }
    if (!std::erase(checked, pos)) {
        checked.push_back(pos);
    }
    select(checked.empty() ? pos : checked.back());
    checked_ = std::move(checked);
    if (checked_.size() < 2) {
        return;
    }

    auto const& first = entries_[visible_[checked_.front()]];
    common_ = {};
    common_.title = first.group + L" · " + std::to_wstring(checked_.size()) + L" selected";
    common_.options = first.options;
    common_.selected = first.selected;
    for (auto i : checked_) {
        auto const& other = entries_[visible_[i]];
        if (other.selected != common_.selected) {
            common_.selected.clear();
        }
        std::erase_if(common_.options, [&](ReviewOption const& option) {
            return std::ranges::find(other.options, option.value, &ReviewOption::value) == other.options.end();
        });
    }
    for (auto& option : common_.options) {
        if (!option.group_label.empty()) {
            option.label = option.group_label;
        }
    }
    common_.detail = common_.options.empty() ? L"No shared choices." : L"Choose a value for all selected entries.";
}

void ReviewBrowser::follow(std::size_t index) {
    query_.clear();
    problems_only_ = false;
    auto child = index;
    for (std::size_t depth = 0; depth < nodes_.size(); ++depth) {
        auto const parent = index_.find(entries_[child].parent);
        if (parent == index_.end()) {
            break;
        }
        child = parent->second;
        nodes_[child].collapsed = false;
    }
    filter();
    if (auto match = std::ranges::find(visible_, index); match != visible_.end()) {
        select(static_cast<std::size_t>(match - visible_.begin()));
    }
}

void ReviewBrowser::filter() {
    model_id_.clear();
    auto const previous = selected_key();
    visible_.clear();
    // Search includes descendants of collapsed nodes. Keep the expansion state
    // intact so clearing a search restores the hierarchy.
    if (!query_.empty() || problems_only_) {
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            auto const& row = entries_[i];
            if (problems_only_ && !row.warning && !row.blocking) {
                continue;
            }
            if (query_.empty() || contains(row.title, query_) || contains(row.detail, query_) || contains(row.technical_detail, query_) ||
                contains(row.identity, query_) || matches_id(row.key, query_)) {
                visible_.push_back(i);
            }
        }
    } else {
        std::vector<std::size_t> pending(roots_.rbegin(), roots_.rend());
        while (!pending.empty()) {
            auto const i = pending.back();
            pending.pop_back();
            visible_.push_back(i);
            auto const& node = nodes_[i];
            if (!node.collapsed) {
                for (auto child : node.children) {
                    nodes_[child].depth = node.depth + 1;
                }
                pending.insert(pending.end(), node.children.rbegin(), node.children.rend());
            }
        }
    }
    auto const match = std::ranges::find_if(visible_, [&](auto i) { return entries_[i].key == previous; });
    select(match == visible_.end() ? 0U : static_cast<std::size_t>(match - visible_.begin()));
}

void ReviewBrowser::build(Widget& parent, std::string id, Rect bounds, Controls& controls, Refresh refresh, Choose choose,
                          ChooseBatch batch) {
    auto const& style = controls.style();
    auto const& theme = style.theme;
    float const row_h = review_row_height(style);
    float const pitch = review_pitch(style);
    float const bar_step = row_h + 4.F;
    auto&       body = parent.add(control_widget(id, Role::Group, bounds, L"Review"));
    body.clip_children = true;
    float const width = std::max(320.F, bounds.width);
    float const height = std::max(100.F, bounds.height);
    float const minimum = std::min(190.F, width * .42F);
    float const split = std::clamp(width * fraction_, minimum, width - minimum);
    auto&       divider = body.add(control_widget(id + ".split", Role::Splitter, {split - 4.F, 0.F, 8.F, height}, L"Resize entries"));
    bind_resize(
        divider, resize_, {.minimum = minimum, .maximum = width - minimum}, [this, width] { return fraction_ * width; },
        [this, width, refresh](float x) {
            fraction_ = x / width;
            refresh({});
        },
        [] {});
    divider.on_paint = [theme](Widget const& self, DrawList& out) {
        out.rectangle({self.bounds.x + 3.F, self.bounds.y, 2.F, self.bounds.height},
                      self.hovered || self.focused || self.captured ? theme.accent : theme.border);
    };
    float const search_label_w =
        std::max(50.F, std::ceil(measure_text(L"Search", 500.F, style.role(TextRole::Control)).width) + style.field_inset_x());
    label(body, id + ".search.label", {0.F, 0.F, search_label_w, row_h}, L"Search", style);
    auto& search = body.add(control_widget(id + ".search", Role::TextField,
                                           {search_label_w + 1.F, 0.F, std::max(40.F, split - search_label_w - 11.F), row_h},
                                           L"Search entries and diagnostics"));
    controls.bind_text(
        search, query_,
        [this, refresh](std::wstring value) {
            query_ = std::move(value);
            filter();
            refresh({});
        },
        true);
    auto const  decisions = std::ranges::count(entries_, true, &ReviewEntry::blocking);
    bool const  next = decisions > 1 || (decisions && (visible_.empty() || !entries_[visible_[selected_]].blocking));
    auto const  next_title = decisions > 1 ? L"Next decision" : L"Show decision";
    float const next_w =
        next
            ? std::max(130.F, std::ceil(measure_text(next_title, 500.F, style.role(TextRole::Control)).width) + style.field_inset_x() * 3.F)
            : 0.F;
    bool const  stack = next && split < next_w + 160.F;
    bool const  filter_available = problems_only_ || decisions || std::ranges::any_of(entries_, &ReviewEntry::warning);
    float const list_top = (stack ? 3.F : filter_available ? 2.F : 1.F) * bar_step;
    if (next) {
        auto const bounds_next =
            stack ? Rect{0.F, 2.F * bar_step, split - 10.F, row_h} : Rect{split - next_w - 10.F, bar_step, next_w, row_h};
        button(body, id + ".next", bounds_next, next_title, style, [this, id, refresh] {
            auto const start = visible_.empty() ? 0U : visible_[selected_] + 1;
            for (size_t i = 0; i < entries_.size(); ++i) {
                auto const index = (start + i) % entries_.size();
                if (entries_[index].blocking) {
                    follow(index);
                    refresh(id + ".row." + selected_key());
                    return;
                }
            }
        });
    }
    if (filter_available) {
        button(
            body, id + ".filter", {0.F, bar_step, std::max(40.F, split - (next && !stack ? next_w + 16.F : 10.F)), row_h},
            problems_only_ ? L"Show all entries" : L"Problems only", style,
            [this, refresh] {
                problems_only_ = !problems_only_;
                filter();
                refresh({});
            },
            problems_only_);
    }
    if (visible_.empty()) {
        label(body, id + ".empty", {0.F, list_top, split - 10.F, pitch}, L"No matching entries", style);
        return;
    }
    Rect const area{0.F, list_top, split - 22.F, std::max(0.F, height - list_top)};
    bool const hierarchy = query_.empty() && !problems_only_;
    if (model_id_ != id) {
        model_id_ = id;
        std::vector<CollectionItem> items;
        items.reserve(visible_.size());
        std::vector<std::size_t> ancestors;
        for (auto index : visible_) {
            auto const& row = entries_[index];
            ancestors.resize(hierarchy ? nodes_[index].depth : 0);
            auto const parent_index = ancestors.empty() ? std::optional<std::size_t>{} : ancestors.back();
            ancestors.push_back(items.size());
            items.push_back({id + ".row." + row.key,
                             (row.blocking  ? L"Blocked · "
                              : row.warning ? L"Warning · "
                                            : L"") +
                                 row.title,
                             parent_index});
        }
        model_.update(std::move(items), 1, pitch, area.height, top_);
    } else {
        model_.layout(1, pitch, area.height, top_);
    }
    float const pad_y = style.metrics.min_padding_y * 2.F + 4.F;
    auto        realized = model_.visible_fitting(top_, style.role(TextRole::Control), pad_y);
    if (std::exchange(reveal_, false)) {
        top_ = model_.reveal(selected_, top_);
        realized = model_.visible_fitting(top_, style.role(TextRole::Control), pad_y);
    }
    float const actual_pitch = model_.pitch();
    float const actual_row_h = std::max(row_h, actual_pitch - 2.F);
    float const extent = model_.extent();
    auto&       list = body.add(control_widget(id + ".entries", Role::Tree, area, L"Entries"));
    controls.bind_scroll_region(list, top_, extent);
    list.semantics.selection = SelectionSemantics{.selected = {id + ".row." + selected_key()}, .required = true};
    auto const activate = [this, id, refresh](std::size_t pos) {
        select(pos);
        refresh(id + ".row." + selected_key());
    };
    bind_virtual_items(
        list, model_, realized,
        [this, container = list.id](std::size_t i) {
            auto const& item = model_.items()[i];
            Semantics   semantics{};
            semantics.item = ItemSemantics{container, i == selected_};
            return SemanticNode{item.id,
                                container,
                                Role::TreeItem,
                                item.label,
                                {},
                                {},
                                true,
                                false,
                                {Action::Activate, Action::Focus, Action::ScrollIntoView},
                                std::move(semantics),
                                item.id};
        },
        [this, activate, refresh](std::size_t i, Action action) {
            if (action == Action::Activate) {
                activate(i);
                return true;
            }
            if (action == Action::Focus || action == Action::ScrollIntoView) {
                top_ = model_.reveal(i, top_);
                refresh(action == Action::Focus ? model_.items()[i].id : std::string{});
                return true;
            }
            return false;
        });
    for (auto i = realized.begin; i < realized.end; ++i) {
        float const y = actual_pitch * static_cast<float>(i) - top_;
        auto const  index = visible_[i];
        auto const& row = entries_[index];
        auto const& node = nodes_[index];
        bool const  branch = hierarchy && !node.children.empty();
        float       x = hierarchy ? std::min(area.width * .5F, 16.F * static_cast<float>(node.depth)) : 0.F;
        auto const  expand = [this, activate, i, index](bool open) {
            select(i);
            nodes_[index].collapsed = !open;
            filter();
            activate(selected_);
        };
        if (branch) {
            float const btn_w = std::max(26.F, actual_row_h);
            button(list, id + ".expand." + row.key, {x, y, btn_w, actual_row_h}, node.collapsed ? L"▸" : L"▾", style,
                   [expand, open = node.collapsed] { expand(open); });
            x += btn_w + 1.F;
        }
        if (batch && !row.group.empty()) {
            float const box_w = std::max(27.F, actual_row_h);
            auto&       box =
                list.add(control_widget(id + ".check." + row.key, Role::Toggle, {x, y, box_w, actual_row_h}, L"Select " + row.title));
            bool const checked = std::ranges::find(checked_, i) != checked_.end();
            bind_toggle(box, checked ? ToggleState::On : ToggleState::Off, [this, i, refresh, focus = box.id](ToggleState) {
                toggle(i);
                refresh(focus);
            });
            style_button(box, style, {.quiet = true, .icon_only = true, .icon = checked ? L'\xe73a' : L'\xe739'});
            x += box_w + 1.F;
        }
        auto const& data = model_.items()[i];
        auto&       entry = button(
            list, data.id, {x, y, std::max(0.F, area.width - x), actual_row_h}, data.label, style, [activate, i] { activate(i); },
            i == selected_, Role::TreeItem);
        entry.target_id = row.key;
        entry.semantics.item = ItemSemantics{list.id, i == selected_};
        if (branch) {
            bind_disclosure(entry, !node.collapsed, expand);
        }
        entry.on_input = [this, activate, expand, branch, collapsed = node.collapsed,
                          handler = std::move(entry.on_input)](Widget& item, InputEvent const& event) {
            if (branch && event.type == InputType::KeyDown && event.key == (collapsed ? 0x27U : 0x25U)) {
                expand(collapsed);
                return InputReply::Handled;
            }
            if (auto next = model_.navigate(item.id, event, true)) {
                activate(*next);
                return InputReply::Handled;
            }
            return handler(item, event);
        };
    }
    controls.add_scrollbar(body, id + ".entries.scroll", {split - 20.F, area.y, 10.F, area.height}, top_, extent);
    details(body, id, {split + 12.F, 0.F, width - split - 24.F, height}, controls, std::move(refresh), std::move(choose), std::move(batch));
}

void ReviewBrowser::details(Widget& parent, std::string const& id, Rect bounds, Controls& controls, Refresh refresh, Choose choose,
                            ChooseBatch batch) {
    auto const& style = controls.style();
    float const row_h = review_row_height(style);
    float const pitch = review_pitch(style);
    float const header_band = row_h + 6.F;
    bool const  multiple = batch && checked_.size() > 1;
    auto const& row = multiple ? common_ : entries_[visible_[selected_]];
    if (multiple) {
        choose = [this, batch](std::string, std::string value) {
            std::vector<std::string> keys;
            for (auto pos : checked_) {
                keys.push_back(entries_[visible_[pos]].key);
            }
            batch(std::move(keys), std::move(value));
        };
    }
    float const width = bounds.width;
    float const height = std::max(0.F, bounds.height - header_band);
    float const fields = property_inspector_height(style, row.fields.size());
    bool const  compare = !row.previous.empty() || !row.local.empty() || !row.incoming.empty();
    float const compare_h = std::max(30.F, pitch);
    auto const& detail = show_detail_ && !row.technical_detail.empty() ? row.technical_detail : row.detail;
    float const lines = std::ceil(measure_text(detail, width, style.role(TextRole::Control), TextOverflow::Wrap).height) + 12.F;
    float const images = row.before_image || row.after_image ? std::max(90.F, row_h * 3.F) : 0.F;
    float const dep_heading_h = std::max(26.F, std::ceil(style.line_height(TextRole::Heading)) + 6.F);
    float const dependency_top = fields + (compare ? 2.F * compare_h : 0.F) + lines + images;
    float const search_top =
        dependency_top + (row.dependencies.empty() ? 0.F : dep_heading_h + pitch * static_cast<float>(row.dependencies.size()));
    auto const  total = row.options.size() + (row.shared_options ? row.shared_options->size() : 0U);
    bool const  searchable = row.shared_options || total > 5;
    float const start = search_top + (searchable ? row_h + 6.F : 0.F);
    auto const  count = target_query_.empty() ? (row.shared_options && !row.options.empty() ? row.options.size() : total) : matches_.size();
    auto const  option_at = [](ReviewEntry const& entry, std::size_t index) -> ReviewOption const& {
        return index < entry.options.size() ? entry.options[index] : entry.shared_options->at(index - entry.options.size());
    };
    float const content = start + pitch * static_cast<float>(searchable ? std::max(std::size_t{1}, count) : count);
    bool const  jump = total && start + pitch > height;
    float const choices_w =
        jump ? std::max(80.F, std::ceil(measure_text(L"Choices", 400.F, style.role(TextRole::Control)).width) + style.field_inset_x() * 3.F)
             : 0.F;
    auto const  details_title = show_detail_ ? L"Summary" : L"Show details";
    float const details_w = row.technical_detail.empty()
                                ? 0.F
                                : std::max(102.F, std::ceil(measure_text(details_title, 400.F, style.role(TextRole::Control)).width) +
                                                      style.field_inset_x() * 3.F);
    float const right_reserved = (jump ? choices_w + 6.F : 0.F) + (details_w > 0.F ? details_w + 6.F : 0.F);
    label(parent, id + ".title", {bounds.x, 0.F, std::max(40.F, width - right_reserved), row_h}, row.title, style, true);
    if (!row.technical_detail.empty()) {
        button(parent, id + ".details", {bounds.x + width - (jump ? choices_w + 6.F + details_w : details_w), 0.F, details_w, row_h},
               details_title, style, [this, refresh] {
                   show_detail_ = !show_detail_;
                   detail_top_ = 0;
                   refresh({});
               });
    }
    if (jump) {
        button(parent, id + ".choices", {bounds.x + width - choices_w, 0.F, choices_w, row_h}, L"Choices", style,
               [this, refresh, search_top, focus = searchable ? id + ".targets.search" : id + ".choice." + option_at(row, 0).value] {
                   detail_top_ = search_top;
                   refresh(focus);
               });
    }
    auto& pane = parent.add(control_widget(id + ".selection", Role::Panel, {bounds.x, header_band, width, height}, L"Selected entry"));
    controls.bind_scroll_region(pane, detail_top_, content);
    float y = -detail_top_;
    if (!row.fields.empty()) {
        property_inspector(pane, id + ".properties", {0.F, y, width, fields}, style, row.fields);
        y += fields;
    }
    if (compare) {
        comparison_row(pane, id + ".local", {0.F, y, width, compare_h}, style, L"Local edit", row.previous, row.local);
        comparison_row(pane, id + ".incoming", {0.F, y + compare_h, width, compare_h}, style, L"Incoming", row.previous, row.incoming);
        y += 2.F * compare_h;
    }
    label(pane, id + ".detail", {0.F, y, width, lines}, detail, style);
    y += lines;
    if (images > 0.F) {
        image_comparison(pane, id + ".images", {0.F, y, width, images - 6.F}, style, row.before_image, row.after_image);
        y += images;
    }
    if (!row.dependencies.empty()) {
        label(pane, id + ".dependencies", {0.F, y, width, dep_heading_h}, L"Dependencies", style, true);
        y += dep_heading_h;
        auto const first_link = static_cast<std::size_t>(std::max(0.F, -y) / pitch);
        for (auto i = first_link; i < row.dependencies.size(); ++i) {
            float const pos = y + pitch * static_cast<float>(i);
            if (pos >= height) {
                break;
            }
            auto const& key = row.dependencies[i];
            auto const  found = index_.find(key);
            auto const  link = id + ".dependency." + std::to_string(i);
            if (found == index_.end()) {
                label(pane, link, {0.F, pos, width, row_h}, L"Unavailable · " + std::wstring(key.begin(), key.end()), style);
            } else {
                button(pane, link, {0.F, pos, width, row_h}, entries_[found->second].title, style,
                       [this, id, refresh, target = found->second] {
                           follow(target);
                           refresh(id + ".row." + selected_key());
                       });
            }
        }
    }
    if (searchable) {
        auto& search = pane.add(control_widget(id + ".targets.search", Role::TextField, {0.F, search_top - detail_top_, width, row_h},
                                               row.shared_options ? L"Search alternatives…" : L"Search choices"));
        controls.bind_text(
            search, target_query_,
            [this, refresh, option_at, search_top, total, index = visible_[selected_]](std::wstring query) {
                if (visible_.empty() || visible_[selected_] != index || query == target_query_) {
                    return;
                }
                target_query_ = std::move(query);
                matches_.clear();
                if (!target_query_.empty()) {
                    for (std::size_t i = 0; i < total; ++i) {
                        auto const& option = option_at(checked_.size() > 1 ? common_ : entries_[index], i);
                        if (contains(option.label, target_query_) || matches_id(option.value, target_query_)) {
                            matches_.push_back(i);
                        }
                    }
                }
                detail_top_ = search_top;
                refresh({});
            },
            true);
        if (!count) {
            label(pane, id + ".targets.empty", {0.F, start - detail_top_, width, row_h}, L"No matching choices", style);
        }
    }
    auto const first = static_cast<std::size_t>(std::max(0.F, detail_top_ - start) / pitch);
    for (auto i = first; i < count; ++i) {
        float const pos = start + pitch * static_cast<float>(i) - detail_top_;
        if (pos >= height) {
            break;
        }
        auto const& option = option_at(row, target_query_.empty() ? i : matches_[i]);
        button(
            pane, id + ".choice." + option.value, {0.F, pos, width, row_h}, option.label, style,
            [choose, key = row.key, value = option.value, selected = row.selected] {
                if (selected != value) {
                    choose(key, value);
                }
            },
            row.selected == option.value);
    }
    controls.add_scrollbar(parent, id + ".selection.scroll", {bounds.x + width + 2.F, header_band, 10.F, height}, detail_top_, content);
}
} // namespace tajs::ui
