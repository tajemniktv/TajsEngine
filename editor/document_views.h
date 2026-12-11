#pragma once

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
    float                y = 0.F;
    std::array<bool, 3>  sections{true, false, true};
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
    bool                       project_selected = false;
    bool                       diagnostics = false;
    std::wstring               search;
    float                      scroll_y = 0.F;
    std::optional<std::size_t> group;
};

enum class OutlinerFilter { All, Visible, Hidden };

struct LevelDocumentViewState {
    scene::EntityId                     selected_entity = 0;
    std::string                         selected_component;
    scene::Camera                       camera{}, bookmark{};
    std::unordered_set<scene::EntityId> hidden;
    std::unordered_set<scene::EntityId> collapsed_entities;
    TransformTool                       transform_tool = TransformTool::Select;
    bool                                terrain_sculpt = false;
    bool                                terrain_sculpt_available = false;
    assets::TerrainBrush                terrain_brush{};
    assets::AssetId                     terrain_brush_texture{};
    assets::AssetId                     foliage_mesh{};
    float                               foliage_spacing_m = 2.F;
    renderer::Output                    output = renderer::Output::Lighting;
    bool                                reference_override = false;
    bool                                sky_clock_finished = false;
    bool                                framed = false;
    float                               outliner_y = 0.F, details_y = 0.F;
    std::wstring                        outliner_search;
    bool                                expand_objects = true;
    OutlinerFilter                      outliner_filter = OutlinerFilter::All;
    std::array<bool, 9>                 sections{true, true, true, true, true, false, false, true, false};
    scene::EntityId                     inspected_entity = 0;
    std::string                         inspected_component;
    bool                                focus_component = false;

    [[nodiscard]] renderer::Output render_output() const { return reference_override ? renderer::Output::PathReference : output; }
};

struct DocumentView {
    ViewId                                    id;
    scene::DocumentKey                        document;
    HostId                                    host;
    std::shared_ptr<AssetDocumentViewState>   asset_state;
    std::shared_ptr<LevelDocumentViewState>   level_state;
    std::shared_ptr<ProjectSettingsViewState> project_settings_state;
};

struct DocumentTab {
    ViewId                                              view;
    scene::DocumentKey                                  document;
    std::wstring                                        title;
    bool                                                dirty;
    std::shared_ptr<AssetDocumentViewState>             asset_state{};
    std::shared_ptr<LevelDocumentViewState>             level_state{};
    std::shared_ptr<ProjectSettingsViewState>           project_settings_state{};
    std::shared_ptr<scene::ProjectRenderSettings const> project_settings{};

    bool operator==(DocumentTab const&) const = default;
};

// Each document has one editor view. Host changes keep the view's identity and state.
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

    ViewId open(scene::DocumentKey document, bool activate_view = true, bool graph_asset = false) {
        if (auto const* existing = find(document)) {
            if (activate_view) {
                activate(existing->id);
            }
            return existing->id;
        }
        auto const view = next_view_++;
        bool const asset = document.kind == scene::DocumentKind::Asset;
        bool const level_view = document.kind == scene::DocumentKind::Level || graph_asset;
        bool const project_settings = document.kind == scene::DocumentKind::ProjectSettings;
        views_.push_back({.id = view,
                          .document = document,
                          .host = main_document_host,
                          .asset_state = asset ? std::make_shared<AssetDocumentViewState>() : nullptr,
                          .level_state = level_view ? std::make_shared<LevelDocumentViewState>() : nullptr,
                          .project_settings_state = project_settings ? std::make_shared<ProjectSettingsViewState>() : nullptr});
        if (activate_view) {
            activate(view);
        }
        return view;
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
