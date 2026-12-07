# Editor UI

The Win64 editor uses [TajsUI](tajs-ui.md) with Catppuccin Frappé styling. The main workspace and detached asset editors each present through their own swap chain on the shared D3D12 device. File selection uses the Windows file picker.

## Design tokens and components

`engine/ui/tajs_ui.h` defines the palette and reusable theme tokens.

| Token | Value | Use |
| --- | --- | --- |
| Canvas / chrome / panel | `#1A1A28` / `#202030` / `#28293A` | Workspace background, toolbars, and panel surfaces |
| Field / border / selected | `#37384C` / `#424358` / `#54476F` | Inputs, separators, and pressed or highlighted rows |
| Text / muted | `#C6D0F5` / `#A5ADCE` | Labels and secondary text |
| Accent / live / warning | `#CA9EE6` / `#81C8BE` / `#EF9F76` | Primary actions and focus, live status, and warnings |
| Type | Segoe UI, 14 DIP body | Regular body and semibold headings |
| Spacing and control height | 8 and 28 DIP | Standard control geometry |

Use the shared workspace button, numeric field, slider, and disclosure widgets. They handle focus, Tab traversal, and keyboard activation. Reserve dropdowns for choosing between options. Display editable values in labeled rows with scrollable groups.

Launching the editor without a project opens an untitled Level. Save it to create a project descriptor and its first Level under `Content/Levels`. The workspace prompts for unsaved changes when leaving a project. **Save** completes the requested action only if saving succeeds, **Discard** proceeds without saving that scope, and **Cancel** or Escape keeps the current session.

## Commands and selection

`editor/editor_commands.cpp` describes actions and labels. `editor/editor_shortcuts.cpp` maps Win64 host keys to those actions. Global shortcuts, viewport shortcuts, buttons, menus, and semantic widget actions share the same action IDs. The editing session manages drafts and history and sends authored mutations through the shared authoring API.

The Outliner and viewport share one entity selection. Entity IDs identify the target and array positions are resolved against the current Level. The Details panel, Outliner highlight, and viewport outline follow the same selection. The Outliner eye hides an entity and its descendants in this editor viewport. **Visible** in the Static Mesh Component is authored and applies to saved Levels and captures. Switching Levels clears selection, and undo or redo restores the selection stored with the edit.

While a text input is focused, Ctrl+Z edits its buffer. Outside text inputs, Ctrl+Z and Ctrl+Y operate on the open project's authoring history. Undo and Redo are also available under **File**.

The axis marker in the lower left shows the camera's orientation in world space. Choose **Move** (**G**), **Rotate** (**R**), **Scale** (**T**) or **Combined** (**U**). In Combined, drag a line to move, a ring to rotate or an endpoint to scale. The Move and Combined center handles translate in the selected XZ plane. The Scale center handle scales all axes. **World / Local** (**L**) selects the axes. **Snap** (**X**) applies increments of 0.25 m, 15 degrees, and 10 percent to the drag. A completed drag is one undo step.

Details exposes parent-local position, XYZ rotation in degrees, and entity scale. These transforms place the entity's components and affect descendants. Cameras, spotlights and directional lights aim along their entity's local +Z axis. Put a component on its own child entity when it needs an independent pose or scale. The editor preserves shear in the stored affine basis, including shear introduced by preserving world transforms when reparenting. Reflections are displayed as signed Z scale. The viewport overlays stay out of PNG and offscreen captures.

Viewport navigation and camera bookmarks belong to the editor session for each Level. Activating a Camera changes the authored Level camera used for offscreen captures. **Look through camera** copies the selected Camera's current view to the viewport. **Align camera to viewport** edits the selected Camera entity's transform and keeps its authored lens settings.

## Property editing and transactions

`engine/scene/material_properties.h` maps each stable `MaterialProperty` to its authored name, label, value kind, unit, and validation range. `material_edit` owns property availability, validation, and override changes. Editors should use these definitions when creating rows and submit edits through the scene authoring functions.

**Add entity** makes a new entity from a template. **Add component** attaches a capability to the selected entity while keeping its ID and transform. An entity can carry one component of each family. The light variants share one Light component slot. Details shows attached components in collapsible sections. Open an assigned Material or Material Instance to author its surface properties. Opening or closing a section is local UI state and leaves Level history intact.

The material editor places texture bindings beside their related **Surface** and **Optics** parameters. The texture picker assigns, clears or resets the reference. Use the adjacent UV control for sampling options. Normalized values such as roughness and metallic offer sliders and precise numeric input. Lavender labels mark overrides.

Color fields expose linear RGB numbers and a display-space swatch. Click the swatch to open the TajsUI color editor. The linear channels retain HDR values. Distance fields follow the editor's units preference.

Numeric and color channel fields commit on Enter or focus loss and restore their last accepted value with Escape. Invalid values leave the document untouched and report the validation error in the editor status. A value with no effective change adds no undo entry. Texture pickers and boolean edits use the same scene publication and history path.

Inspector edits carry the Level session and, for entity fields, the target ID. The editing session stages authored changes, publishes them to the renderer as needed, and records accepted edits in shared engine history. A viewport drag previews the transform, commits once when released, and rolls back on Escape or canceled capture. Switching Levels keeps their drafts and history in the open project. Undo or redo opens the Level affected by the edit. An asterisk marks a Level with unsaved edits. **Save project** publishes all dirty Levels, assets, and project settings together. Closing or reopening the project ends that editing session.

### File-based authoring

`scene::PropertyEdit` addresses an entity and a stable property key. `--list-properties` prints supported keys, types, units, and reset availability as tab-separated columns. Use `--set-property ENTITY KEY VALUE` to edit a level entity. Enter boolean values as `true` or `false`. Use `--reset-property ENTITY KEY` for resettable fields. Edit the material assigned to a mesh slot with the asset inspector or `--set-asset-property ASSET_ID KEY VALUE`.

Both edit flags can appear in the same batch, and edits apply in command-line order. If any edit fails, the destination is left untouched. Use `--open` for the source and `--save-level` for the destination.

## Workspace docking

Drag Outliner and Details tabs onto either side of the viewport or onto a side dock's tab strip. Content can also dock in the bottom drawer. Place Content, Output Log, and Diagnostics in the same drawer area and switch between them from the drawer strip. Drag a tab onto another tab to reorder it. Drag a divider to resize the area. **Focus view** temporarily hides the panels. The Preferences menu can restore the default layout.

The footer shows total CPU utilization and utilization on the rendering adapter. GPU utilization reports the busiest engine on that adapter across processes. The viewport displays editor presentation FPS, completed renderer GPU time and Path Reference sample progress separately. **Diagnostics** shows the effective provider and timings for the last completed frame. [Windows GPU utilization](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)

**Settings** opens a detachable window. The **Project** tab applies rendering defaults and quality profiles to the shared project draft.
The **Editor** tab applies personal preferences and local cache settings. **Dock in editor** and **Detach window** preserve the current tab
and its draft. Save project persists applied Project changes.

Dock rectangles and splitters belong to `workspace_layout`. The Outliner and Content drawer realize only visible rows or cards with overscan. Workspace layout is saved with editor preferences independently of Level save and undo.

## Content and asset documents

Content starts at the project's first content root. Use the breadcrumb menu to visit ancestor folders or switch roots. Search within the current folder and its descendants, and use the asset-type filter to narrow the results. Files, folders, assets and Levels appear in both grid and list views. Double-click or press Enter to open an entry. The context menu offers file operations and appropriate native asset actions. Native Level moves and renames preserve identity, while duplicates get a new Level ID. Deleting the startup Level requires selecting a replacement.

Save project drafts before renaming or moving a folder that contains native documents. Open Levels and native asset references follow the move. Use the individual asset and Level commands to duplicate or delete native documents. A source file moved with its folder may need **Relink source** before reimport.

Drag a mesh or Composition into the viewport to place it. Drag a compatible Material or Texture onto its corresponding slot or binding. Drag an Outliner entity onto another entity to reparent it while retaining world placement. Content accepts source-file drops from Windows for glTF, GLB and supported images.

Open asset editors as docked document tabs or detach them to separate windows. All hosts edit the same project's assets and share its save and undo history. Use Details for quick contextual edits. A Composition document can edit names and local positions in its reusable graph. Existing editable placements keep their own entity data.

The Content Browser and asset inspectors share one bounded preview cache. Meshes, materials, and Compositions render with a dedicated camera and lighting on the editor's graphics device. Matching resident geometry and images can be shared with the Level viewport. Texture previews fit the native aspect ratio and show transparency over a checkerboard. Preview requests rerun when the asset or a dependency changes. Unavailable previews offer a diagnostic in the tooltip and Output Log.
