#include "engine/ui/gallery.h"
#include "engine/ui/text_layout.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::ui {
namespace {
constexpr float         margin = 16.F;
constexpr std::uint32_t escape_key = 0x1b;

Widget panel(std::string id, Rect area, std::wstring title, Color fill) {
    auto item = control_widget(std::move(id), Role::Panel, area, std::move(title));
    item.clip_children = true;
    item.on_paint = [fill](Widget const& self, DrawList& out) { out.rectangle(self.bounds, fill, 8.F); };
    return item;
}

float measured_story_extent(Widget const& body) {
    float extent = 0.F;
    for (auto const& child : body.children) {
        if (!child->visible) {
            continue;
        }
        float const h = child->placement.height > 0.F        ? child->placement.height
                        : child->preferred_size.height > 0.F ? child->preferred_size.height
                                                             : child->min_size.height;
        extent = std::max(extent, child->placement.y + h);
    }
    return extent;
}
} // namespace

Gallery::Gallery(Theme theme, Controls::Clipboard clipboard, bool catalog)
    : controls_(
          tree_, make_shared_ui_style(theme, {}, 1.F), [this](bool layout) { layout ? invalidate() : tree_.invalidate(Dirty::Paint); },
          std::move(clipboard)),
      menu_(tree_, controls_, pending_focus_, [this] { invalidate(); }), catalog_(catalog) {}

void Gallery::add(GalleryStory story) {
    if (story.id.empty() || story.id == "coverage" || !story.build || std::ranges::contains(stories_, story.id, &GalleryStory::id)) {
        throw std::invalid_argument("Gallery stories require a unique ID and a builder.");
    }
    stories_.push_back(std::move(story));
    invalidate();
}

bool Gallery::select(std::string_view id) {
    auto const found = std::ranges::find(stories_, id, &GalleryStory::id);
    if (!id.empty() && found == stories_.end()) {
        return false;
    }
    auto const index = id.empty() ? std::nullopt : std::optional(static_cast<std::size_t>(found - stories_.begin()));
    if (selected_ != index) {
        controls_.finish_edit(false);
        menu_.close();
        selected_ = index;
        scroll_ = 0.F;
        invalidate();
    }
    return true;
}

void Gallery::resize(Size viewport, float dpi) {
    if (viewport_ != viewport || dpi_ != dpi) {
        viewport_ = viewport;
        dpi_ = dpi;
        invalidate();
    }
}

void Gallery::set_caption(float height, std::function<void(Widget&)> build) {
    caption_height_ = height;
    caption_ = std::move(build);
    invalidate();
}

void Gallery::invalidate() {
    rebuild_ = true;
    tree_.invalidate(Dirty::Layout);
}

void Gallery::focus_next(std::string id) {
    pending_focus_ = std::move(id);
    invalidate();
}

bool Gallery::input(InputEvent const& event) {
    arrange();
    if (selected_ && stories_[*selected_].shortcut && stories_[*selected_].shortcut(*this, event)) {
        return true;
    }
    if (event.type == InputType::KeyDown && event.key == escape_key && tree_.captured()) {
        return tree_.dispatch(event);
    }
    return menu_.input(event) || tree_.dispatch(event);
}

Tree& Gallery::tree() {
    arrange();
    return tree_;
}

DrawList const& Gallery::draw() {
    arrange();
    if (has(tree_.dirty(), Dirty::Paint)) {
        draw_.clear();
        tree_.draw(draw_);
        tree_.clear_dirty(Dirty::Paint);
    }
    return draw_;
}

Widget& Gallery::label(Widget& parent, std::string id, Rect area, std::wstring text, bool heading,
                       std::shared_ptr<UiStyle const> style_override) const {
    auto const& active = style_override ? *style_override : this->style();
    auto const  text_style = active.role(heading ? TextRole::Title : TextRole::Body);
    auto const  color = heading ? active.theme.text : active.theme.muted;
    auto        item = control_widget(std::move(id), Role::Label, area, std::move(text));
    item.text_style = text_style;
    item.on_paint = [text_style, color](Widget const& self, DrawList& out) {
        out.text(self.bounds, self.label, text_style, color, TextOverflow::Wrap);
    };
    return parent.add(std::move(item));
}

Widget& Gallery::button(Widget& parent, std::string id, Rect area, std::wstring title, std::function<void()> invoke, ButtonStyle style,
                        bool enabled, Role role, std::wstring value, std::shared_ptr<UiStyle const> style_override) const {
    auto const& active = style_override ? *style_override : this->style();
    auto        item = control_widget(std::move(id), role, area, std::move(title));
    item.value = std::move(value);
    item.enabled = enabled;
    item.preferred_size = {area.width, area.height};
    style_button(item, active, style);
    bind_button(item, std::move(invoke));
    return parent.add(std::move(item));
}

void Gallery::arrange() {
    Rect const viewport{.width = viewport_.width, .height = viewport_.height};
    if (!std::exchange(rebuild_, false)) {
        if (has(tree_.dirty(), Dirty::Layout)) {
            tree_.arrange(viewport);
        }
        return;
    }
    auto const& ui_style = style();
    auto const& palette = ui_style.theme;
    float const catalog_row = std::max(36.F, ui_style.control_height() + 8.F);
    auto        root = control_widget("gallery", Role::Window, viewport, L"TajsUI Gallery");
    root.on_paint = [fill = palette.canvas](Widget const& self, DrawList& out) { out.rectangle(self.bounds, fill); };
    if (caption_) {
        caption_(root);
    }

    float const side = catalog_ ? std::min(208.F, viewport.width * .32F) : 0.F;
    float const body_x = catalog_ ? side + 2.F * margin : margin;
    float const top = catalog_ ? (caption_ ? caption_height_ + 10.F : 54.F) : caption_height_ + margin;
    if (catalog_) {
        if (!caption_) {
            label(root, "gallery.title", {margin, 8.F, viewport.width - 2.F * margin, 37.F}, L"TajsUI Gallery", true);
        }
        auto& nav = root.add(
            panel("gallery.catalog", {margin, top, side, std::max(0.F, viewport.height - top - margin)}, L"Catalog", palette.chrome));
        float const nav_height = catalog_row * static_cast<float>(stories_.size() + 1);
        auto&       pages = nav.add(control_widget("gallery.pages", Role::Group, {0.F, 0.F, side, nav.placement.height}, L"Examples"));
        auto        add_page = [&](std::string const& id, std::wstring const& title, std::size_t row, bool active) {
            button(pages, "gallery.page." + id, {5.F, static_cast<float>(row) * catalog_row + 3.F, side - 20.F, catalog_row - 6.F}, title,
                   [this, key = row ? id : std::string{}] { select(key); }, {.active = active, .quiet = true});
        };
        add_page("coverage", L"Coverage", 0, !selected_);
        for (std::size_t i = 0; i < stories_.size(); ++i) {
            add_page(stories_[i].id, stories_[i].title, i + 1, selected_ == i);
        }
        controls_.layout_scroll_content(pages, catalog_scroll_, nav_height);
        controls_.add_scrollbar(nav, "gallery.catalog.scroll", {side - 12.F, 1.F, 10.F, nav.placement.height - 2.F}, catalog_scroll_,
                                nav_height);
    }

    auto&       pane = root.add(panel(
        "gallery.preview", {body_x, top, std::max(0.F, viewport.width - body_x - margin), std::max(0.F, viewport.height - top - margin)},
        L"Preview", palette.panel));
    auto const* story = selected_ ? &stories_[*selected_] : nullptr;
    auto const  body_width = std::max(0.F, pane.placement.width - 2.F * margin - 10.F);
    label(pane, "gallery.heading", {margin, 8.F, body_width, 32.F}, story ? story->title : L"Coverage", true);
    auto const available = std::max(0.F, pane.placement.height - 48.F);
    auto const initial_height =
        story ? std::max(available, story->minimum_height) : std::max(available, 60.F * static_cast<float>(stories_.size()) + 8.F);
    auto& scroll = pane.add(control_widget("gallery.scroll", Role::Group, {margin, 41.F, body_width, available}, L"Example content"));
    auto& body = scroll.add(control_widget("gallery.story", Role::Group, {0.F, 0.F, body_width, initial_height}));
    if (story) {
        story->build(*this, body);
    } else {
        float y = 0.F;
        for (auto const& entry : stories_) {
            button(body, "gallery.coverage." + entry.id, {0.F, y, std::min(body_width, 220.F), ui_style.control_height()}, entry.title,
                   [this, id = entry.id] {
                       select(id);
                       focus_next("gallery.page." + id);
                   },
                   {.quiet = true});
            float const cover_h = std::max(
                29.F,
                std::ceil(measure_text(entry.coverage, std::max(1.F, body_width - 10.F), ui_style.role(TextRole::Body)).height) + 6.F);
            label(body, "gallery.covers." + entry.id, {10.F, y + ui_style.control_height() + 2.F, body_width - 10.F, cover_h},
                  entry.coverage);
            y += ui_style.control_height() + cover_h + 4.F;
        }
    }
    float const derived_height = std::max(story ? story->minimum_height : 0.F, measured_story_extent(body));
    body.placement.height = std::max(available, derived_height);
    controls_.layout_scroll_content(scroll, scroll_, derived_height);
    controls_.add_scrollbar(pane, "gallery.preview.scroll", {pane.placement.width - 14.F, 42.F, 10.F, available}, scroll_, derived_height);
    if (story && story->overlay) {
        story->overlay(*this, root);
    }
    menu_.build(root, viewport_);
    tree_.replace(std::move(root));
    tree_.arrange(viewport);
    if (!pending_focus_.empty()) {
        tree_.focus(std::exchange(pending_focus_, {}));
    }
}
} // namespace tajs::ui
