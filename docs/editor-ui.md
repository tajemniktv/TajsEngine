# Editor UI

The Win64 editor uses [TajsUI](tajs-ui.md) with Catppuccin Frappé styling. The workspace is drawn into the application window's D3D12 swap chain. File selection uses the Windows file picker.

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

Use the workspace save prompt for an unsaved document or catalog. **Save** completes the requested action only if saving succeeds, **Discard** proceeds without saving that scope, and **Cancel** or Escape keeps the current session.

## Commands and selection

`editor/editor_commands.cpp` describes actions and labels. `editor/editor_shortcuts.cpp` maps Win64 host keys to those actions. Global shortcuts, viewport shortcuts, buttons, menus, and semantic widget actions share the same action IDs. The editing session dispatches the events and owns their effects.

The Outliner and viewport share one entity selection. Entity IDs identify the target and array positions are resolved against the current document. The directional light has its own selection state. The Details panel, Outliner highlight, and viewport outline follow the same selection. Hiding an entity in the viewport is a local display action. It can leave that entity selected in the Outliner. Switching scenes clears selection, and undo or redo restores the selection stored with the edit.

While a text input is focused, Ctrl+Z edits its buffer. Outside text inputs, Ctrl+Z and Ctrl+Y operate on scene history. Undo and Redo are also available under **File**.

The axis marker in the lower left shows the camera's orientation in world space. In **Move**, drag a labeled X, Y, or Z handle to translate along that axis. **World / Local** or **L** switches the gizmo orientation. The center handle moves in the ground plane. Parented entities still show parent-local fields in Details, and the drag readout shows the resulting world position. The marker and gizmo are viewport overlays and stay out of PNG and offscreen captures.

## Property editing and transactions

`engine/scene/material_properties.h` maps each stable `MaterialProperty` to its authored name, label, value kind, unit, and validation range. `material_edit` owns property availability, validation, and override changes. Editors should use these definitions when creating rows and submit edits through the scene authoring functions.

Details shows **Transform**, **Dimensions** or **Scale**, and **Lighting** according to the selection. A selected surface exposes its material sections below the transform fields. Opening or closing a group is local UI state and leaves scene history intact.

**Surface**, **Optics**, and **Textures** share a scrollable inspector. Normalized values such as roughness and metallic offer sliders and precise numeric input. Lavender labels mark overrides. Texture bindings have direct **Choose**, **Clear**, and **Reset** controls.

Color fields expose linear RGB numbers and a display-space swatch. Click the swatch to open the TajsUI color editor. The linear channels retain HDR values. Distance fields follow the editor's units preference.

Numeric and color channel fields commit on Enter or focus loss and restore their last accepted value with Escape. Invalid values leave the document untouched and report the validation error in the editor status. A value with no effective change adds no undo entry. Texture pickers and boolean edits use the same scene publication and history path.

Inspector edits carry the scene session and, for entity fields, the target ID. A queued edit from a previous scene or stale selection is dropped. The editing session validates a staged document, publishes it when the renderer needs new scene data, and records one history entry for an accepted edit. A viewport drag previews movement, commits once when released, and rolls back on Escape or canceled capture. The saved revision identifies the history state on disk, so undoing back to that state clears the unsaved marker.

### File-based authoring

`scene::PropertyEdit` addresses an entity and a stable property key. `--list-properties` prints the supported keys, types, units, and reset availability as tab-separated columns. Use `--set-property ENTITY KEY VALUE` to set a name, local position axis, or material property. Enter vector-valued material colors as comma-separated linear RGB, booleans as `true` or `false`, and texture paths relative to your working directory or as absolute paths. An empty texture value clears the slot. Use `--reset-property ENTITY KEY` to restore an inherited material property. The older `--set-roughness` flag remains available.

Both edit flags can appear in the same batch, and edits apply in command-line order. If any edit fails, the destination is left untouched. Use `--scene` for the source and `--save-scene` for the destination.

## Workspace docking

Use the **Layout** menu in the title bar to place the Outliner and Details in either side dock. **Scene settings** opens from the same bar. Content shows asset cards in the bottom drawer and a list in a side dock. The drawer strip switches between **Content**, **Output Log**, and **Diagnostics**. With Outliner active on the left, the bottom drawer spans both the Outliner and the viewport. Resizing, selecting a side dock tab, and changing placement or visibility update the workspace preferences. **Focus** temporarily hides the panels.

The footer shows total CPU utilization and utilization on the rendering adapter. GPU utilization reports the busiest engine on that adapter across processes, and missing counters appear as a dash. Frame timing and path sample progress remain in the viewport. **Diagnostics** shows the effective provider and timings for the last completed frame. [Windows GPU utilization](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)

Dock rectangles and splitters belong to `workspace_layout`. The Outliner and Content drawer realize only visible rows or cards with overscan. The Content drawer generates cached display thumbnails through a separate preview camera and lighting context. These previews do not use the scene renderer or reset its history. Workspace layout is saved with editor preferences independently of scene save and undo.
