#pragma once
#include "editor/material_preview.h"
#include <future>

#include "editor/editor_commands.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/scene/document.h"
#include "engine/project/document_key.h"
#include "engine/assets/terrain.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tajs::scene {
struct ProjectRenderSettings;
}

namespace tajs::editor {
using ViewId = std::uint64_t;
using HostId = std::uint64_t;

inline constexpr HostId main_document_host = 0;

struct AssetDocumentViewState {
    MaterialPreview      material_preview{};
    float                y = 0.F;
    std::array<bool, 5>  sections{true, false, true, false, true};
    bool                 show_material_sources = false;
    bool                 show_collision = false;
    bool                 regenerate_collision = false;
    assets::TerrainBrush terrain_brush{};
    struct TerrainStroke {
        std::shared_ptr<assets::TerrainSource const> source;
        assets::TerrainSource                        preview;
        assets::TerrainBrush                         brush;
        std::vector<assets::TerrainStrokePoint>      points;
    };
    std::optional<TerrainStroke> terrain_stroke{};
};

struct ProjectSettingsViewState {
    std::filesystem::path                         storage_project;
    std::shared_future<std::vector<std::wstring>> storage;

    bool                       project_selected = false;
    bool                       diagnostics = false;
    std::wstring               search;
    float                      scroll_y = 0.F;
    std::optional<std::size_t> group;
    bool                       modified_render_settings_only = false;
    float                      render_groups_scroll_y = 0.F;
};

enum class OutlinerFilter { All, Visible, Hidden };

struct SourceEditContext {
    assets::AssetId source;
    scene::EntityId placement;
    bool operator==(SourceEditContext const&) const = default;
};

struct SceneDocumentViewState {
    struct AnimationCursor {
        assets::AssetId source{};
        std::size_t     clip = 0, track = 0, key = 0;
    };
    scene::EntityId                       selected_entity = 0;
    scene::Camera                         camera{}, bookmark{};
    scene::EntityId                       preview_camera = 0;
    scene::CameraClipping                 camera_clipping{};
    std::unordered_set<scene::EntityId>   hidden;
    std::unordered_set<scene::EntityId>   collapsed_entities;
    TransformTool                         transform_tool = TransformTool::Select;
    bool                                  navigation_tools = false;
    float                                 navigation_tools_y = 0.F;
    bool                                  terrain_sculpt = false;
    float                                 terrain_tools_y = 0.F;
    assets::TerrainBrush                  terrain_brush{};
    assets::AssetId                       terrain_brush_texture{};
    assets::AssetId                       foliage_mesh{};
    float                                 foliage_spacing_m = 2.F;
    renderer::Output                      output = renderer::Output::Lighting;
    unsigned                              debug_light = 0;
    bool                                  reference_override = false;
    bool                                  sky_clock_finished = false;
    bool                                  framed = false;
    float                                 outliner_y = 0.F, details_y = 0.F;
    std::wstring                          outliner_search;
    bool                                  expand_objects = true;
    OutlinerFilter                        outliner_filter = OutlinerFilter::All;
    std::unordered_map<std::string, bool> inspector_sections;
    AnimationCursor                       animation_cursor{};
    std::array<bool, 3>                   environment_sections{};
    scene::EntityId                       inspected_entity = 0;
    std::string                           focus_component;
    std::optional<SourceEditContext>      source_edit{};

    [[nodiscard]] renderer::Output render_output() const { return reference_override ? renderer::Output::PathReference : output; }
};

struct DocumentView {
    ViewId                                    id;
    scene::DocumentKey                        document;
    HostId                                    host;
    std::shared_ptr<AssetDocumentViewState>   asset_state;
    std::shared_ptr<SceneDocumentViewState>   level_state;
    std::shared_ptr<ProjectSettingsViewState> project_settings_state;
    unsigned                                  level_view_number = 1;
};

struct DocumentTab {
    ViewId                                              view;
    scene::DocumentKey                                  document;
    std::wstring                                        title;
    bool                                                dirty;
    std::shared_ptr<AssetDocumentViewState>             asset_state{};
    std::shared_ptr<SceneDocumentViewState>             level_state{};
    std::shared_ptr<ProjectSettingsViewState>           project_settings_state{};
    std::shared_ptr<scene::ProjectRenderSettings const> project_settings{};

    bool operator==(DocumentTab const&) const = default;
};

// Normal opens reuse a view. Extra Scene views share the document key and own their view state.
class DocumentViews {
public:
    [[nodiscard]] DocumentView const* find(ViewId view) const {
        auto const found = std::ranges::find(views_, view, &DocumentView::id);
        return found == views_.end() ? nullptr : &*found;
    }

    [[nodiscard]] DocumentView const* find(scene::DocumentKey document) const {
        auto const found = std::ranges::find(views_, document, &DocumentView::document);
        return found == views_.end() ? nullptr : &*found;
    }

    [[nodiscard]] DocumentView const* find(scene::DocumentKey document, HostId host) const {
        if (auto const* selected = find(active(host)); selected && selected->document == document) {
            return selected;
        }
        auto const found =
            std::ranges::find_if(views_, [&](DocumentView const& view) { return view.document == document && view.host == host; });
        return found == views_.end() ? nullptr : &*found;
    }

    [[nodiscard]] bool has_other_view(scene::DocumentKey document, ViewId except) const {
        return std::ranges::any_of(views_, [&](DocumentView const& view) { return view.document == document && view.id != except; });
    }

    ViewId open(scene::DocumentKey document, bool activate_view = true) {
        if (auto const* existing = find(document)) {
            if (activate_view) {
                activate(existing->id);
            }
            return existing->id;
        }
        auto const view = next_view_++;
        bool const asset = document.kind == scene::DocumentKind::Asset;
        bool const level_view = document.kind == scene::DocumentKind::Scene;
        bool const project_settings = document.kind == scene::DocumentKind::ProjectSettings;
        views_.push_back({.id = view,
                          .document = document,
                          .host = main_document_host,
                          .asset_state = asset ? std::make_shared<AssetDocumentViewState>() : nullptr,
                          .level_state = level_view ? std::make_shared<SceneDocumentViewState>() : nullptr,
                          .project_settings_state = project_settings ? std::make_shared<ProjectSettingsViewState>() : nullptr});
        if (activate_view) {
            activate(view);
        }
        return view;
    }

    ViewId duplicate_level(ViewId source) {
        auto const* original = find(source);
        if (!original || original->document.kind != scene::DocumentKind::Scene) {
            return {};
        }
        auto const& previous = *original->level_state;
        auto        state = std::make_shared<SceneDocumentViewState>();
        state->camera = previous.camera;
        state->bookmark = previous.bookmark;
        state->framed = previous.framed;
        state->output = previous.output;
        state->debug_light = previous.debug_light;
        state->reference_override = previous.reference_override;
        unsigned number = 1;
        for (auto const& view : views_) {
            if (view.document == original->document) {
                number = std::max(number, view.level_view_number);
            }
        }
        auto const id = next_view_++;
        views_.push_back({.id = id,
                          .document = original->document,
                          .host = main_document_host,
                          .asset_state = {},
                          .level_state = std::move(state),
                          .project_settings_state = {},
                          .level_view_number = number + 1});
        return id;
    }

    bool activate(ViewId view) {
        auto const* found = find(view);
        if (!found) {
            return false;
        }
        active_.insert_or_assign(found->host, view);
        return true;
    }

    bool move(ViewId view, HostId host) {
        auto const found = std::ranges::find(views_, view, &DocumentView::id);
        if (found == views_.end()) {
            return false;
        }
        auto const previous_host = found->host;
        active_.insert_or_assign(host, view);
        found->host = host;
        if (host != previous_host) {
            replace_active(previous_host, view);
        }
        return true;
    }

    bool close(ViewId view) {
        auto const found = std::ranges::find(views_, view, &DocumentView::id);
        if (found == views_.end()) {
            return false;
        }
        auto const host = found->host;
        views_.erase(found);
        replace_active(host, view);
        return true;
    }

    void clear() {
        views_.clear();
        active_.clear();
    }

    [[nodiscard]] ViewId active(HostId host = main_document_host) const {
        auto const found = active_.find(host);
        return found == active_.end() ? ViewId{} : found->second;
    }

    [[nodiscard]] std::span<DocumentView const> ordered() const { return views_; }

private:
    void replace_active(HostId host, ViewId removed) {
        auto const active = active_.find(host);
        if (active == active_.end() || active->second != removed) {
            return;
        }
        auto const previous = std::find_if(views_.rbegin(), views_.rend(), [host](auto const& view) { return view.host == host; });
        if (previous == views_.rend()) {
            active_.erase(active);
        } else {
            active->second = previous->id;
        }
    }

    std::vector<DocumentView>          views_;
    std::unordered_map<HostId, ViewId> active_;
    ViewId                             next_view_ = 1;
};
} // namespace tajs::editor
