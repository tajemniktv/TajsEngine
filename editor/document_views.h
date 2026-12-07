#pragma once

#include "engine/renderer/frame/frame_options.h"
#include "engine/scene/document.h"
#include "engine/scene/document_key.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tajs::editor {
using ViewId = std::uint64_t;
using HostId = std::uint64_t;

inline constexpr HostId main_document_host = 0;

struct AssetDocumentViewState {
    float               y = 0.F;
    std::array<bool, 3> sections{true, false, true};
    scene::EntityId     composition_entity = 0;
};

enum class OutlinerFilter { All, Visible, Hidden };

struct LevelDocumentViewState {
    scene::EntityId                     selected_entity = 0;
    scene::Camera                       camera{}, bookmark{};
    std::unordered_set<scene::EntityId> hidden;
    renderer::Output                    output = renderer::Output::Lighting;
    bool                                framed = false;
    float                               outliner_y = 0.F, details_y = 0.F;
    std::wstring                        outliner_search;
    bool                                expand_objects = true;
    OutlinerFilter                      outliner_filter = OutlinerFilter::All;
    std::array<bool, 7>                 sections{true, true, true, true, true, false, false};
    scene::EntityId                     inspected_entity = 0;
};

struct DocumentView {
    ViewId                                  id;
    scene::DocumentKey                      document;
    HostId                                  host;
    std::shared_ptr<AssetDocumentViewState> asset_state;
    std::shared_ptr<LevelDocumentViewState> level_state;
};

struct DocumentTab {
    ViewId                                  view;
    scene::DocumentKey                      document;
    std::wstring                            title;
    bool                                    dirty;
    std::shared_ptr<AssetDocumentViewState> asset_state{};
    std::shared_ptr<LevelDocumentViewState> level_state{};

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

    ViewId open(scene::DocumentKey document, bool activate_view = true) {
        if (auto const* existing = find(document)) {
            if (activate_view) {
                activate(existing->id);
            }
            return existing->id;
        }
        auto const view = next_view_++;
        bool const asset = document.kind == scene::DocumentKind::Asset;
        views_.push_back({.id = view,
                          .document = document,
                          .host = main_document_host,
                          .asset_state = asset ? std::make_shared<AssetDocumentViewState>() : nullptr,
                          .level_state = asset ? nullptr : std::make_shared<LevelDocumentViewState>()});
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
