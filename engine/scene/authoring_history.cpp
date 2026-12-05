#include "engine/scene/authoring_history.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::scene {

std::uint64_t AuthoringHistory::allocate_revision() {
    if (next_revision_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Authoring history revision exhausted.");
    }
    return next_revision_++;
}

void AuthoringHistory::reset(AuthoringSnapshot &current, AuthoringSnapshot initial) {
    initial.revision = allocate_revision();
    current = std::move(initial);
    undo_.clear();
    redo_.clear();
}

void AuthoringHistory::finish_commit() {
    constexpr std::size_t history_limit = 64;
    if (undo_.size() > history_limit) undo_.pop_front();
    redo_.clear();
}

void AuthoringHistory::commit(AuthoringSnapshot &current, AuthoringSnapshot next, bool level_changed,
                              const Prepare &prepare) {
    next.revision = level_changed ? allocate_revision() : current.revision;
    undo_.emplace_back();
    try {
        if (prepare) prepare(next);
    } catch (...) {
        undo_.pop_back();
        throw;
    }
    undo_.back() = {std::move(current), next.selection};
    current = std::move(next);
    finish_commit();
}

void AuthoringHistory::commit_preview(AuthoringSnapshot &current, AuthoringSnapshot before) {
    const auto revision = allocate_revision();
    undo_.push_back({std::move(before), current.selection});
    current.revision = revision;
    finish_commit();
}

bool AuthoringHistory::restore(AuthoringSnapshot &current, HistoryDirection direction, const Prepare &prepare) {
    auto &from = direction == HistoryDirection::Undo ? undo_ : redo_;
    auto &to = direction == HistoryDirection::Undo ? redo_ : undo_;
    if (from.empty()) return false;
    auto &entry = from.back();
    to.emplace_back();
    try {
        if (prepare) prepare(entry.snapshot);
    } catch (...) {
        to.pop_back();
        throw;
    }
    const auto next_entity = std::max(current.document.next_entity_id, entry.snapshot.document.next_entity_id);
    to.back() = {std::move(current), entry.snapshot.selection};
    to.back().snapshot.selection = entry.return_selection;
    current = std::move(entry.snapshot);
    current.document.next_entity_id = next_entity;
    from.pop_back();
    return true;
}

} // namespace tajs::scene
