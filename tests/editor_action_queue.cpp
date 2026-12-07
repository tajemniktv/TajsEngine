#include "editor/editor_action_queue.h"

#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
} // namespace

int main() {
    using namespace tajs::editor;
    try {
        EditorActionQueue       queue;
        constexpr HostId        detached = 7;
        constexpr std::uint64_t project = 2;
        queue.push(main_document_host, project, WorkspaceCommand{Event{.action = Action::Undo}});
        queue.pause(detached);
        queue.push(detached, project, WorkspaceCommand{Event{.action = Action::Redo}});
        bool resolved = false;
        queue.push(detached, project, [&] { resolved = true; }, true);
        auto const prompt = queue.next(project);
        require(prompt && prompt->host == detached && prompt->completes_transition, "Only the owning dialog can advance the transition.");
        require(!queue.next(project), "Commands from all views must wait during the dialog.");
        queue.resume();
        std::get<EditorActionQueue::Continuation>(prompt->action)();
        require(resolved, "The dialog continuation must remain available.");
        for (auto const expected : {Action::Undo, Action::Redo}) {
            auto const next = queue.next(project);
            require(next && std::get<Event>(std::get<WorkspaceCommand>(next->action)).action == expected,
                    "Pending edits must replay in order when a dialog resolves.");
        }
        queue.pause(detached);
        queue.push(main_document_host, project, WorkspaceCommand{Event{.action = Action::SaveProject}});
        require(!queue.next(project), "An old project command must wait until the leave dialog resolves.");
        queue.resume();
        queue.push(main_document_host, project + 1, WorkspaceCommand{Event{.action = Action::OpenFile}});
        auto const next = queue.next(project + 1);
        require(next && std::get<Event>(std::get<WorkspaceCommand>(next->action)).action == Action::OpenFile,
                "Changing projects must invalidate deferred commands from the previous session.");
        require(!queue.next(project + 1), "Only the current project command should remain.");
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
