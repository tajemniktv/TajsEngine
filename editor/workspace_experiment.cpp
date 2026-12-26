#include "editor/workspace_internal.h"

#include <algorithm>
#include <format>

namespace tajs::editor {
using namespace ui;

void Workspace::show_experiment(capture::Experiment draft, std::function<void(capture::Experiment)> start) {
    auto& s = *state_;
    if (s.modal) {
        return;
    }
    auto& form = s.begin_modal();
    form.title = L"Compare renderers";
    form.experiment = std::make_unique<State::ExperimentView>(std::move(draft), std::move(start));
    s.pending_focus = "experiment.a.raster";
    s.request();
}

void Workspace::State::build_experiment(Item& root) {
    auto const& draft = modal->experiment->draft;
    float const w = std::min(width - 24.F, 668.F);
    float const h = std::min(height - 24.F, 420.F);
    float const inner = w - 32.F;
    float const step = (h - 24.F) / 12.F;
    float const row = std::min(step - 3.F, ui_style->control_height());
    auto& dialog = ui::add_modal_dialog(root, "modal", {.width = width, .height = height}, {(width - w) * .5F, (height - h) * .5F, w, h},
                                        modal->title, *ui_style);
    auto const line = [&](float index) { return Box{16.F, 10.F + index * step, inner, row}; };
    label(dialog, "modal.title", line(0), modal->title, accent, true);
    auto const source = source_edit_name.empty() ? scene_name : scene_name + L" / " + source_edit_name;
    label(dialog, "experiment.inputs", line(1),
          std::format(L"{} × {}  ·  Frozen Edit view, including unsaved edits  ·  {}", draft.width, draft.height, source));
    label(dialog, "experiment.fixed", line(2), L"Composable lighting  ·  Full meshes and mip chains  ·  Fresh history", muted);

    using enum scene::PrimaryVisibility;
    constexpr std::array shadow_names{L"Hard", L"Filtered", L"Contact-hardening", L"Ray traced", L"Off"};
    static_assert(shadow_names.size() == renderer::techniques.size());
    for (std::size_t i = 0; i != draft.variants.size(); ++i) {
        auto const& variant = draft.variants[i];
        auto const  prefix = std::string(i ? "experiment.b." : "experiment.a.");
        auto const  y = line(i ? 5.6F : 3.2F).y;
        label(dialog, prefix + "title", {16.F, y, 24.F, row}, i ? L"B" : L"A", accent, true);
        float const x = 44.F;
        float const span = inner - 28.F;
        auto const  select = [this, i](scene::PrimaryVisibility value) {
            modal->experiment->draft.variants[i].primary = value;
            request();
        };
        label(dialog, prefix + "primary", {x, y, .15F * span, row}, L"Primary");
        button(
            dialog, prefix + "raster", {x + .15F * span, y, .425F * span - 2.F, row}, L"Raster", [select] { select(Raster); }, true,
            variant.primary == Raster, Role::Toggle);
        button(
            dialog, prefix + "ray", {x + .575F * span + 2.F, y, .425F * span - 2.F, row}, L"Software rays",
            [select] { select(SoftwareRay); }, true, variant.primary == SoftwareRay, Role::Toggle);
        label(dialog, prefix + "shadows", {x, y + step, .15F * span, row}, L"Shadows");
        constexpr std::array offsets{.15F, .29F, .46F, .72F, .90F, 1.F};
        for (std::size_t j = 0; j != shadow_names.size(); ++j) {
            auto const technique = static_cast<renderer::Technique>(j);
            button(
                dialog, prefix + "shadows." + std::to_string(j),
                {x + offsets[j] * span, y + step, (offsets[j + 1] - offsets[j]) * span - (j + 1 == shadow_names.size() ? 0.F : 4.F), row},
                shadow_names[j],
                [this, i, technique] {
                    modal->experiment->draft.variants[i].shadows = technique;
                    request();
                },
                true, variant.shadows == technique, Role::Toggle);
            tooltips[prefix + "shadows." + std::to_string(j)] = renderer::techniques[j].label;
        }
    }

    label(dialog, "experiment.required", line(8), L"Lighting, linear depth and surface IDs included", text, true);
    constexpr std::array names{L"Base color", L"Normals", L"UV 0", L"Emission", L"Shadow", L"Triangle ID"};
    static_assert(names.size() == capture::diagnostic_outputs.size());
    constexpr std::array cells{0.F, .17F, .33F, .45F, .61F, .82F, 1.F};
    static_assert(cells.size() == names.size() + 1U);
    float const span = inner + 4.F;
    for (std::size_t i = 0; i != names.size(); ++i) {
        auto const output = capture::diagnostic_outputs[i];
        auto const name =
            output == renderer::Output::ShadowVisibility ? std::format(L"Light {} shadow", draft.light_slot) : std::wstring(names[i]);
        button(
            dialog, "experiment.output." + std::to_string(i),
            {16.F + cells[i] * span, line(9).y, (cells[i + 1] - cells[i]) * span - 4.F, row}, name,
            [this, output] {
                auto& selected = modal->experiment->draft.diagnostics;
                if (std::erase(selected, output) == 0) {
                    selected.push_back(output);
                }
                request();
            },
            true, std::ranges::contains(draft.diagnostics, output), Role::Toggle);
    }
    label(dialog, "experiment.results", line(10), L"Open the report from Capture → Open last comparison.", muted);
    button(dialog, "modal.save", {w - 256.F, line(11).y, 144.F, row}, L"Capture both", [this] { finish_modal(0U); }, true, true);
    button(dialog, "modal.cancel", {w - 104.F, line(11).y, 88.F, row}, L"Cancel", [this] { finish_modal(2U); });
}
} // namespace tajs::editor
