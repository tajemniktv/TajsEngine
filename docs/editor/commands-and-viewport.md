# Commands and viewport

[Editor](README.md)

Menus, shortcuts, semantic widget actions, and native window requests enter
the same ordered command path. A command has a document or view target, and
commands from a previous project cannot mutate the current project. Editor
owns selection, tool state and edit previews; Project and World validate
authoritative edits. Content Browser listing and selection are not the workspace
layout.

A Level view owns camera and display state and asks Renderer for new scene
products when its inputs or refinement demand change. Visible active views
schedule animation and other time-driven edits even after the sample budget is
met. A settled scene image can be presented again with new overlays or UI.
Minimized hosts suspend viewport updates. Inactive tabs can relinquish their
view-specific render resources. Active views share device resources and the
bounded submission queue, and each view waits for its own scene submission
before updating its targets.

Converged PNG export owns an independent render view and freezes the originating
Level view's published scene, camera, extent, and render options. Scheduling uses
the shared device queue, and readback follows completion of the final refinement
submission. The renderer owns the refinement policy shared with CLI captures.
Cancel the job from the workspace status bar, including when a Level view is
inactive or closed. The export fails after 30 seconds without submission or
fence progress. A completed PNG replaces its destination atomically.

Viewport terrain sculpting picks against the Level's fine authored geometry.
A captured gesture owns its starting recipe and displays a render-only draft
of the shared terrain asset. Release publishes one native asset edit through the
command path. Cancellation restores the committed viewport, and stale recipes
are rejected by asset authoring before publication.
Saving during a captured stroke saves the committed state while leaving the
stroke active until release or cancellation.
