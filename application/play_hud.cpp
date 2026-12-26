#include "application/play_hud.h"

#include "engine/ui/controls/controls.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <utility>

namespace tajs::runtime {
namespace {
constexpr unsigned toggle_hud = 0x70; // F1
constexpr unsigned escape = 0x1b;
constexpr unsigned save_key = 0x74; // F5
constexpr unsigned load_key = 0x78; // F9

struct Captions {
    wchar_t const* heading;
    wchar_t const* light;
    wchar_t const* empty;
    wchar_t const* previous;
    wchar_t const* next;
    wchar_t const* dim;
    wchar_t const* off;
    wchar_t const* on;
    wchar_t const* brighten;
    wchar_t const* language;
    wchar_t const* resume;
};

constexpr Captions english{
    L"Play controls", L"Light", L"No adjustable lights", L"Previous", L"Next", L"Dim", L"Turn off", L"Turn on", L"Brighten",
    L"Polski",        L"Resume"};
constexpr Captions polish{L"Sterowanie", L"Światło",    L"Brak świateł do regulacji",
                          L"Poprzednie", L"Następne",   L"Przyciemnij",
                          L"Wyłącz",     L"Włącz",      L"Rozjaśnij",
                          L"English",    L"Wróć do gry"};
} // namespace

std::wstring_view PlayHud::heading() const { return polish_ ? polish.heading : english.heading; }

std::wstring_view PlayHud::checkpoint_feedback(CheckpointAction action) const {
    if (action == CheckpointAction::Save) {
        return polish_ ? L"Zapisano stan" : L"State saved";
    }
    if (action == CheckpointAction::Restore) {
        return polish_ ? L"Wczytano stan" : L"State restored";
    }
    return polish_ ? L"Nie udało się zmienić stanu" : L"Checkpoint failed";
}

PlayHud::CheckpointAction PlayHud::apply_checkpoint() {
    auto action = std::exchange(pending_, CheckpointAction::None);
    if (action == CheckpointAction::Save) {
        auto intensities = previous_;
        play_.save();
        saved_intensities_ = std::move(intensities);
    } else if (action == CheckpointAction::Restore) {
        auto intensities = saved_intensities_;
        if (!play_.restore()) {
            return CheckpointAction::None;
        }
        previous_ = std::move(intensities);
        revision_ = 0;
        tree_.cancel();
    } else {
        return action;
    }
    dirty_ = true;
    return action;
}

bool PlayHud::input(core::InputEvent const& event) {
    using enum core::InputType;
    if (event.type == KeyDown && (event.key == toggle_hud || (event.key == escape && visible_))) {
        if (!event.repeat) {
            if (play_.session().has_player()) {
                play_.session().controls().reset();
            }
            tree_.cancel();
            visible_ = !visible_;
            if (visible_) {
                dirty_ = true;
                refresh();
                tree_.focus(lights_.empty() ? "hud.language" : "hud.toggle");
            }
        }
        return true;
    }
    if (!visible_) {
        return false;
    }
    if (event.type == KeyDown && !event.control && !event.alt && play_.supports_checkpoint() &&
        (event.key == save_key || event.key == load_key)) {
        if (!event.repeat && (event.key == save_key || play_.saved())) {
            pending_ = event.key == save_key ? CheckpointAction::Save : CheckpointAction::Restore;
        }
        return true;
    }
    refresh();
    tree_.dispatch(event);
    if (!visible_) {
        tree_.cancel();
    } else if (dirty_) {
        refresh();
    }
    return true;
}

void PlayHud::draw(ui::DrawList& list, ui::Size viewport) {
    if (!visible_) {
        return;
    }
    if (viewport != viewport_) {
        viewport_ = viewport;
        dirty_ = true;
    }
    refresh();
    tree_.draw(list);
}

void PlayHud::set_intensity(float intensity) {
    auto const current = play_.session().level().get<scene::LightComponent>(selection_).properties.intensity;
    if (current > 0) {
        previous_[selection_] = current;
    }
    play_.session().set_light_intensity(selection_, intensity);
    dirty_ = true;
}

void PlayHud::refresh() {
    if (revision_ != play_.session().scene_revision()) {
        revision_ = play_.session().scene_revision();
        std::vector<scene::EntityId> active;
        auto const&                  level = play_.session().level();
        for (auto const& light : play_.session().world().lights) {
            if (!light.entity) {
                continue;
            }
            auto const* source = level.try_get<scene::LightComponent>(light.entity);
            if (source && (source->properties.color.x > 0 || source->properties.color.y > 0 || source->properties.color.z > 0)) {
                active.push_back(light.entity);
            }
        }
        if (lights_ != active) {
            lights_ = std::move(active);
            dirty_ = true;
        }
    }
    if (!std::exchange(dirty_, false)) {
        return;
    }

    auto const& text = polish_ ? polish : english;
    // Runtime HUD uses its own independent profile, never reading editor preferences.
    auto const     style = ui::default_ui_style();
    auto const&    theme = style->theme;
    ui::Rect const viewport{.width = viewport_.width, .height = viewport_.height};
    auto           root = ui::control_widget("hud", ui::Role::Window, viewport, text.heading);
    root.style = style;
    float const width = std::clamp(viewport.width - 24.F, 180.F, 348.F);
    float const content = width - 24.F;
    float const gap = style->section_gap();
    float const half = (content - gap) / 2.F;
    float const third = (content - 2.F * gap) / 3.F;
    float const heading_h = std::max(26.F, std::ceil(style->line_height(ui::TextRole::Heading)) + 6.F);
    float const body_h = std::max(26.F, std::ceil(style->line_height(ui::TextRole::Body)) + 6.F);
    float const button_h = std::max(32.F, style->control_height() + 4.F);
    float const button_step = button_h + gap;
    float const value_y = 9.F + heading_h + 1.F;
    float const controls_y = value_y + body_h + gap + 4.F;
    float       bottom = lights_.empty() ? controls_y : controls_y + 2.F * button_step;
    float const panel_height = bottom + (play_.supports_checkpoint() ? button_step : 0.F) + button_h + 16.F;
    auto&       panel = root.add(ui::control_widget("hud.lighting", ui::Role::Panel, {12, 12, width, panel_height}));
    panel.on_paint = [theme](auto const& self, ui::DrawList& out) {
        out.rectangle(self.bounds, theme.chrome, theme.panel_radius, theme.border);
    };
    auto label = [&](std::string id, float y, float h, std::wstring caption, bool heading) {
        auto       item = ui::control_widget(std::move(id), ui::Role::Label, {12, y, content, h}, std::move(caption));
        auto const text_style = style->role(heading ? ui::TextRole::Heading : ui::TextRole::Body);
        item.text_style = text_style;
        auto const color = heading ? theme.text : theme.muted;
        item.on_paint = [text_style, color](auto const& self, ui::DrawList& out) {
            out.text(self.bounds, self.label, text_style, color, ui::TextOverflow::Ellipsis);
        };
        panel.add(std::move(item));
    };
    auto button = [&](std::string id, float x, float y, float w, std::wstring caption, auto action, bool enabled = true) {
        auto item = ui::control_widget(std::move(id), ui::Role::Button, {x, y, w, button_h}, std::move(caption));
        item.enabled = enabled;
        ui::style_button(item, *style);
        ui::bind_button(item, std::move(action));
        panel.add(std::move(item));
    };
    label("hud.title", 9, heading_h, text.heading, true);
    if (lights_.empty()) {
        label("hud.value", value_y, body_h, text.empty, false);
    } else {
        auto const selected = std::ranges::find(lights_, selection_);
        auto const index = selected == lights_.end() ? std::size_t{} : static_cast<std::size_t>(selected - lights_.begin());
        selection_ = lights_[index];
        auto const& source = play_.session().level().get<scene::LightComponent>(selection_);
        auto const  value = source.properties.intensity;
        auto const  unit = source.kind == scene::LightKind::Directional ? L"lx" : L"cd";
        label("hud.value", value_y, body_h, std::format(L"{} {} / {}   ·   {:.4g} {}", text.light, index + 1, lights_.size(), value, unit),
              false);
        auto select = [this](std::size_t i) {
            selection_ = lights_[i % lights_.size()];
            dirty_ = true;
        };
        button("hud.previous", 12, controls_y, half, text.previous, [=, this] { select(index + lights_.size() - 1); }, lights_.size() > 1);
        button("hud.next", 12 + half + gap, controls_y, half, text.next, [=] { select(index + 1); }, lights_.size() > 1);
        float const row2_y = controls_y + button_step;
        button("hud.dim", 12, row2_y, third, text.dim, [this, value] { set_intensity(value * .5F); }, value > 0);
        button("hud.toggle", 12 + third + gap, row2_y, third, value > 0 ? text.off : text.on, [this, value] {
            set_intensity(value > 0 ? 0.F : previous_.contains(selection_) ? previous_.at(selection_) : 1.F);
        });
        button(
            "hud.brighten", 12 + 2.F * (third + gap), row2_y, third, text.brighten,
            [this, value] { set_intensity(value > 0 ? value * 2.F : 1.F); }, value < std::numeric_limits<float>::max() / 32.F);
    }
    if (play_.supports_checkpoint()) {
        button("hud.save", 12, bottom, half, polish_ ? L"Zapisz stan  F5" : L"Save state  F5",
               [this] { pending_ = CheckpointAction::Save; });
        button(
            "hud.load", 12 + half + gap, bottom, half, polish_ ? L"Wczytaj stan  F9" : L"Load state  F9",
            [this] { pending_ = CheckpointAction::Restore; }, play_.saved());
        bottom += button_step;
    }
    button("hud.language", 12, bottom, half, text.language, [this] {
        polish_ = !polish_;
        dirty_ = true;
    });
    button("hud.resume", 12 + half + gap, bottom, half, text.resume, [this] { visible_ = false; });
    tree_.replace(std::move(root));
    tree_.arrange(viewport);
}
} // namespace tajs::runtime
