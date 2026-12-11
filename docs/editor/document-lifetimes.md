# Document, view, and window lifetimes

[Editor](README.md)

An authored document is identified by its Project document key. A view has its
own selection, camera, display state and host assignment where applicable. A
native window hosts a view. Docking moves that view with its identity and
state intact. Multiple Level views can use the same document key. Their
cameras, selection, render targets and accumulation histories are independent.
All views read the same authored draft and Project undo history.

Closing the last view of a dirty document offers to save or discard its draft.
Closing an additional view preserves the draft in the remaining views. A rejected
or failed save leaves the dirty document available. The
[Project session](../engine/project/open-save-recovery.md) owns undo and publication.
The Editor owns prompts and focus restoration. Pending native presentation
references keep retired hosts alive until the Graphics submission can retire.

The [shared caption](../../editor/window_chrome.cpp) supplies the TajsUI title
bar and available window controls for editor, launcher, startup and Gallery
windows. The Windows host owns the outer border, resize regions and Snap
Layouts. Caption buttons take precedence over resize hit testing at the top
edge, and drag regions follow the same widget tree that is drawn.
