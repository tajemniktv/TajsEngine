# Document, view, and window lifetimes

[Editor](README.md)

An authored document is identified by its Project document key. A view has its
own selection, camera, display state and host assignment where applicable. A
native window hosts a view; it is not the owner of the authored draft. Docking
moves the same view to a different host, rather than reopening the document or
creating an independent save path.

Closing a view and closing a project have different lifetimes. A rejected or
failed save must leave the dirty document available. Undo and publication belong
to the [Project session](../engine/project/open-save-recovery.md), not the window.
The Editor owns prompts and focus restoration. Pending native presentation
references keep retired hosts alive until the Graphics submission can retire.
