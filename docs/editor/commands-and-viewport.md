# Commands and viewport

[Editor](README.md)

Menus, shortcuts, semantic widget actions, and native window requests enter
the same ordered command path. A command has a document or view target, and
commands from a previous project cannot mutate the current project. Editor
owns selection, tool state and edit previews; Project and World validate
authoritative edits. Content Browser listing and selection are not the workspace
layout.

A Level view owns camera and display state and asks Renderer for new scene
products when its inputs or refinement demand change. Scene rendering and UI
presentation advance independently. Renderer snapshots and products are not a
second copy of the authored document.
