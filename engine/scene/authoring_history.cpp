#include "engine/scene/authoring_history.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tajs::scene {
namespace {
LevelDraft take_level(AuthoringSnapshot& snapshot) {
    return {.document = std::move(snapshot.document), .selection = snapshot.selection, .revision = snapshot.revision};
}
} // namespace

void AuthoringHistory::reset(AuthoringSnapshot& current, AuthoringSnapshot initial) {
    if (!initial.level) {
        initial.level = assets::new_asset_id();
    }
    initial.revision = allocate_revision();
    current = std::move(initial);
    undo_.clear();
    redo_.clear();
    parked_.clear();
}

void AuthoringHistory::visit(AuthoringSnapshot& current, AuthoringSnapshot next, Prepare const& prepare) {
    if (!next.level) {
        next.level = assets::new_asset_id();
    }
    if (next.level == current.level) {
        return;
    }
    if (auto const* draft = parked_level(next.level)) {
        next.document = draft->document;
        next.selection = draft->selection;
        next.revision = draft->revision;
    } else {
        next.revision = allocate_revision();
    }
    next.database = current.database;
    next.project_settings = current.project_settings;
    auto const [parked, inserted] = parked_.try_emplace(current.level);
    if (!inserted) {
        throw std::logic_error("The active Level is already parked.");
    }
    try {
        if (prepare) {
            prepare(next);
        }
    } catch (...) {
        static_cast<void>(parked_.erase(parked));
        throw;
    }
    parked->second = take_level(current);
    static_cast<void>(parked_.erase(next.level));
    current = std::move(next);
}

LevelDraft const* AuthoringHistory::parked_level(assets::AssetId const level) const {
    auto const found = parked_.find(level);
    return found == parked_.end() ? nullptr : &found->second;
}

void AuthoringHistory::forget_parked_level(assets::AssetId level) {
    if (parked_.erase(level) == 0ULL) {
        return;
    }
    auto const affected = [level](Entry const& entry) { return entry.snapshot.level == level; };
    std::erase_if(undo_, affected);
    std::erase_if(redo_, affected);
}

void AuthoringHistory::remap_asset_catalogs(AuthoringSnapshot& current, AssetCatalog& saved,
                                            std::function<AssetCatalog(AssetCatalog const&)> const& remap,
                                            std::function<void()> const&                            publish) {
    std::unordered_map<assets::AssetDatabase const*, AssetCatalog> remapped;
    std::vector<std::pair<AssetCatalog*, AssetCatalog>>            updates;
    auto const                                                     stage = [&](AssetCatalog& catalog) {
        if (catalog) {
            auto const found = remapped.find(catalog.get());
            auto const next = found == remapped.end() ? remapped.emplace(catalog.get(), remap(catalog)).first : found;
            updates.emplace_back(&catalog, next->second);
        }
    };
    stage(current.database);
    stage(saved);
    for (auto& entry : undo_) {
        stage(entry.snapshot.database);
    }
    for (auto& entry : redo_) {
        stage(entry.snapshot.database);
    }
    publish();
    for (auto& [catalog, replacement] : updates) {
        *catalog = std::move(replacement);
    }
}

void AuthoringHistory::commit(AuthoringSnapshot& current, AuthoringSnapshot next, bool const level_changed, Prepare const& prepare) {
    next.revision = level_changed ? allocate_revision() : current.revision;
    next.level = current.level;
    static_cast<void>(undo_.emplace_back());
    try {
        if (prepare) {
            prepare(next);
        }
    } catch (...) {
        undo_.pop_back();
        throw;
    }
    undo_.back() = {.snapshot = std::move(current), .return_selection = next.selection};
    current = std::move(next);
    finish_commit();
}

void AuthoringHistory::commit_preview(AuthoringSnapshot& current, AuthoringSnapshot before) {
    auto const revision = allocate_revision();
    undo_.push_back({.snapshot = std::move(before), .return_selection = current.selection});
    current.revision = revision;
    finish_commit();
}

bool AuthoringHistory::restore(AuthoringSnapshot& current, HistoryDirection const direction, Prepare const& prepare) {
    auto& from = direction == HistoryDirection::Undo ? undo_ : redo_;
    auto& to = direction == HistoryDirection::Undo ? redo_ : undo_;
    if (from.empty()) {
        return false;
    }
    auto&      entry = from.back();
    auto       staged = entry.snapshot;
    bool const switching = staged.level != current.level;
    auto       next_entity_id = current.document.next_entity_id;
    if (switching) {
        auto const* other = parked_level(staged.level);
        if (other == nullptr) {
            throw std::logic_error("The history entry needs a parked Level.");
        }
        next_entity_id = other->document.next_entity_id;
    }
    staged.document.next_entity_id = std::max(next_entity_id, staged.document.next_entity_id);
    static_cast<void>(to.emplace_back());
    bool parked_current = false;
    try {
        if (switching) {
            parked_current = parked_.try_emplace(current.level).second;
            if (!parked_current) {
                throw std::logic_error("The active Level is already parked.");
            }
        }
        if (prepare) {
            prepare(staged);
        }
    } catch (...) {
        if (parked_current) {
            static_cast<void>(parked_.erase(current.level));
        }
        to.pop_back();
        throw;
    }
    if (switching) {
        auto& parked = parked_.at(staged.level);
        to.back() = {.snapshot = {.document = std::move(parked.document),
                                  .selection = parked.selection,
                                  .revision = parked.revision,
                                  .database = current.database,
                                  .project_settings = current.project_settings,
                                  .level = staged.level},
                     .return_selection = entry.snapshot.selection};
        parked_.at(current.level) = take_level(current);
        static_cast<void>(parked_.erase(staged.level));
    } else {
        to.back() = {.snapshot = std::move(current), .return_selection = entry.snapshot.selection};
    }
    to.back().snapshot.selection = entry.return_selection;
    current = std::move(staged);
    from.pop_back();
    return true;
}

std::uint64_t AuthoringHistory::allocate_revision() {
    if (next_revision_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Authoring history revision exhausted.");
    }
    return next_revision_++;
}

void AuthoringHistory::finish_commit() {
    if (constexpr std::size_t history_limit = 64U; undo_.size() > history_limit) {
        undo_.pop_front();
    }
    redo_.clear();
}
} // namespace tajs::scene
