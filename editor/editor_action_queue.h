#pragma once

#include "editor/view_commands.h"

#include <list>

namespace tajs::editor {
class EditorActionQueue {
public:
    using Continuation = std::function<void()>;

    struct Entry {
        HostId                                       host;
        std::uint64_t                                project;
        std::variant<WorkspaceCommand, Continuation> action;
        bool                                         completes_transition = false;
    };

    void push(HostId host, std::uint64_t project, WorkspaceCommand command) { pending_.push_back({host, project, std::move(command)}); }

    void push(HostId host, std::uint64_t project, Continuation continuation, bool completes_transition) {
        pending_.push_back({host, project, std::move(continuation), completes_transition});
    }

    [[nodiscard]] std::optional<HostId> transition() const { return transition_; }
    void pause(HostId owner) { transition_ = owner; }

    void resume() {
        transition_.reset();
        pending_.splice(pending_.begin(), deferred_);
    }

    [[nodiscard]] std::optional<Entry> next(std::uint64_t project) {
        while (!pending_.empty()) {
            auto& entry = pending_.front();
            if (entry.project != project) {
                pending_.pop_front();
            } else if (transition_ && (!entry.completes_transition || entry.host != *transition_)) {
                deferred_.splice(deferred_.end(), pending_, pending_.begin());
            } else {
                auto result = std::move(entry);
                pending_.pop_front();
                return result;
            }
        }
        return std::nullopt;
    }

private:
    std::list<Entry>      pending_, deferred_;
    std::optional<HostId> transition_;
};
} // namespace tajs::editor
