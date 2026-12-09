#include "editor/document_views.h"
#include "editor/diagnostics/diagnostics.h"

#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
}

int main() {
    using namespace tajs;
    using editor::HostId;
    using scene::DocumentKey;
    using scene::DocumentKind;
    try {
        editor::DocumentViews registry;
        DocumentKey const     level{DocumentKind::Level, assets::new_asset_id()};
        DocumentKey const     material{DocumentKind::Asset, assets::new_asset_id()};
        DocumentKey const     settings{DocumentKind::ProjectSettings, assets::new_asset_id()};
        auto const            level_view = registry.open(level);
        auto const            material_view = registry.open(material);
        auto const            level_state = registry.find(level)->level_state;
        auto const            material_state = registry.find(material)->asset_state;
        level_state->selected_entity = 72;
        level_state->output = renderer::Output::Normals;
        level_state->reference_override = true;
        material_state->y = 125.F;

        require(registry.open(material) == material_view && registry.ordered().size() == 2,
                "Opening an existing document must focus the original view.");
        constexpr HostId floating = 9;
        require(registry.move(material_view, floating), "The active document must be attachable to another host.");
        require(registry.active() == level_view && registry.active(floating) == material_view,
                "Rehosting must update both hosts and preserve their independent selection.");

        editor::DiagnosticsView                 diagnostics;
        renderer::RenderDiagnosticContext const main_frame{.view_id = level_view, .host_id = editor::main_document_host};
        renderer::RenderDiagnosticContext const detached_frame{.view_id = material_view, .host_id = floating};
        renderer::RenderDiagnosticContext const thumbnail{.view_id = 0, .host_id = editor::main_document_host};
        require(diagnostics.matches_document_frame(main_frame) && diagnostics.matches_document_frame(detached_frame) &&
                    !diagnostics.matches_document_frame(thumbnail),
                "Unfiltered document diagnostics must accept either document and ignore a later thumbnail completion.");
        diagnostics.host_filter = editor::main_document_host;
        require(diagnostics.matches_document_frame(main_frame) && !diagnostics.matches_document_frame(detached_frame) &&
                    !diagnostics.matches_document_frame(thumbnail),
                "Main host zero is a valid filter, but its background thumbnail cannot trigger a document capture.");
        diagnostics.host_filter.reset();
        diagnostics.view_filter = material_view;
        require(!diagnostics.matches_document_frame(main_frame) && diagnostics.matches_document_frame(detached_frame) &&
                    !diagnostics.matches_document_frame(thumbnail),
                "A selected detached document must preserve its frame identity independently of other completions.");
        diagnostics.view_filter = 0;
        require(!diagnostics.matches_document_frame(thumbnail),
                "An explicit zero-view filter must not make background thumbnail work a document frame.");
        require(registry.open(material) == material_view && registry.find(material)->host == floating,
                "Opening a floating document must focus it in its current host.");
        require(registry.move(material_view, editor::main_document_host), "A floating document must dock.");
        require(registry.find(material)->asset_state == material_state && registry.find(material)->asset_state->y == 125.F,
                "Docking must preserve the view state itself.");
        require(registry.find(level)->level_state == level_state && level_state->selected_entity == 72 &&
                    level_state->output == renderer::Output::Normals && level_state->render_output() == renderer::Output::PathReference,
                "Moving another view must preserve the Level's selection and independent reference override.");
        level_state->reference_override = false;
        require(level_state->render_output() == renderer::Output::Normals,
                "Disabling the reference override must reveal the retained ordinary output.");

        auto const settings_view = registry.open(settings);
        auto const settings_state = registry.find(settings)->project_settings_state;
        settings_state->search = L"Shadows";
        settings_state->group = 1U;
        require(registry.move(settings_view, floating) && registry.active() == material_view &&
                    registry.active(floating) == settings_view && registry.find(settings)->project_settings_state == settings_state &&
                    settings_state->search == L"Shadows" && settings_state->group == 1U,
                "Project Settings must share document hosting and preserve its view state.");
        require(registry.close(settings_view) && registry.active(floating) == 0, "Closing Project Settings must clear its floating host.");
        require(registry.close(material_view) && registry.close(level_view) && registry.active() == 0 && registry.ordered().empty(),
                "Closing the final view must leave the workspace empty.");
        auto const reopened = registry.open(level, false);
        require(reopened != level_view && registry.active() == 0 && registry.find(reopened)->document == level,
                "Opening a restored draft in the background must not activate it or reuse a closed view ID.");
        registry.clear();
        require(registry.open(material) != material_view, "Changing projects must invalidate stale view commands.");
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
