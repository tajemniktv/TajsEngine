# Editor UI

The Win64 editor uses native windows and controls with Catppuccin Frappé styling. Keep related properties visible together, name a command for what it does, and make the same action available wherever it is needed. The material inspector and save prompt apply the grouping and messaging patterns from Unity Editor Foundations. [Content organization](https://www.foundations.unity.com/patterns/content-organization) · [Errors and messaging](https://www.foundations.unity.com/patterns/errors-and-messaging) · [Windowing](https://www.foundations.unity.com/patterns/windowing)

## Design tokens and components

`editor/editor_theme.h` owns the palette and reusable Win32 drawing functions.

| Token | Value | Use |
| --- | --- | --- |
| Canvas / chrome / panel | `#1A1A28` / `#202030` / `#28293A` | Workspace background, toolbars, and panel surfaces |
| Field / border / selected | `#37384C` / `#424358` / `#54476F` | Inputs, separators, and pressed or highlighted rows |
| Text / muted | `#C6D0F5` / `#A5ADCE` | Labels and secondary text |
| Accent / live / warning | `#CA9EE6` / `#81C8BE` / `#EF9F76` | Primary actions and focus, live status, and warnings |
| Type | Segoe UI Variable, 15 px body and headings, 17 px title | Regular body, semibold headings and title at 96 DPI |
| Spacing | 4, 8, 16 px | Tight gaps, standard control padding, section spacing |
| Control height / corner diameter | 28 / 12 px | Standard control geometry at 96 DPI |

Use `theme::paint_button` for owner-drawn native buttons. The painter handles the states for primary, selected, pressed, focused, and disabled controls. Preserve native focus, Tab traversal, and keyboard activation when providing custom paint. Reserve dropdowns for choosing between options. Display editable values in labeled rows, with related rows in scrollable groups.

Use `ask_to_save` for an unsaved document or catalog. **Save** completes the requested action only if saving succeeds, **Discard** proceeds without saving that scope, and **Cancel**, Escape, or closing the prompt keeps the current session. File pickers stay on the OS file-dialog path.

## Commands and selection

`editor/editor_commands.cpp` describes actions and labels. `editor/editor_shortcuts.cpp` maps Win32 keys to those actions. Workspace accelerators, viewport shortcuts, buttons, and menus share the same action IDs. The workspace translates control notifications into events. The editing session dispatches them and owns the effect.

The Outliner and viewport share one entity selection. Entity IDs identify the target and array positions are resolved against the current document. The directional light has its own selection state. The Details panel, Outliner highlight, and viewport outline follow the same selection. Hiding an entity in the viewport is a local display action. It can leave that entity selected in the Outliner. Switching scenes clears selection, and undo or redo restores the selection stored with the edit.

While a text input is focused, Ctrl+Z edits its buffer. Outside text inputs, Ctrl+Z and Ctrl+Y operate on scene history. Undo and Redo are also available under **File**.

The axis marker in the lower left shows the camera's orientation in world space. In **Move**, drag a labeled X, Y, or Z handle to translate along that axis. **World / Local** or **L** switches the gizmo orientation. The center handle moves in the ground plane. Parented entities still show parent-local fields in Details, and the drag readout shows the resulting world position. The marker and gizmo are viewport overlays and stay out of PNG and offscreen captures.

## Property editing and transactions

`engine/scene/material_properties.h` maps each stable `MaterialProperty` to its authored name, label, value kind, unit, and validation range. `material_edit` owns property availability, validation, and override changes. Editors should use these definitions when creating rows and submit edits through the scene authoring functions.

Details shows **Transform**, **Dimensions** or **Scale**, and **Lighting** according to the selection. A selected surface exposes its material sections below the transform fields. Opening or closing a group is local UI state and leaves scene history intact.

**Surface**, **Optics**, and **Textures** share a scrollable inspector. Normalized values such as roughness and metallic offer sliders alongside precise numeric input when there is room. Lavender labels mark overrides. Texture rows show the bound image and direct **Choose**, **Clear**, and **Reset** controls. Hover **Choose** to see the source path and UV channel for the current binding.

Color fields expose linear RGB numbers and a display-space swatch. Click the swatch to open the native picker. For HDR colors, the swatch and picker use the current peak channel as the scale when it exceeds 1, so choosing a new tint retains the HDR range. Use the numeric fields to set absolute channel values. Distance fields follow the editor's units preference.

Numeric and color channel fields commit on Enter or focus loss and restore their last accepted value with Escape. Invalid values leave the document untouched and report the validation error in the editor status. A value with no effective change adds no undo entry. Texture pickers and boolean edits use the same scene publication and history path.

Inspector edits carry the scene session and, for entity fields, the target ID. A queued edit from a previous scene or stale selection is dropped. The editing session validates a staged document, publishes it when the renderer needs new scene data, and records one history entry for an accepted edit. A viewport drag previews movement, commits once when released, and rolls back on Escape or canceled capture. The saved revision identifies the history state on disk, so undoing back to that state clears the unsaved marker.

### File-based authoring

`scene::PropertyEdit` addresses an entity and a stable property key. `--list-properties` prints the supported keys, types, units, and reset availability as tab-separated columns. Use `--set-property ENTITY KEY VALUE` to set a name, local position axis, or material property. Enter vector-valued material colors as comma-separated linear RGB, booleans as `true` or `false`, and texture paths relative to your working directory or as absolute paths. An empty texture value clears the slot. Use `--reset-property ENTITY KEY` to restore an inherited material property. The older `--set-roughness` flag remains available.

Both edit flags can appear in the same batch, and edits apply in command-line order. If any edit fails, the destination is left untouched. Use `--scene` for the source and `--save-scene` for the destination.

## Workspace docking

Use the **Layout** menu in the title bar to place the Outliner and Details in either side dock. **Scene settings** opens from the same bar. Content shows asset cards in the bottom drawer and a list in a side dock. The drawer strip switches between **Content**, **Output Log**, and **Diagnostics**. With Outliner active on the left, the bottom drawer spans both the Outliner and the viewport. Resizing, selecting a side dock tab, and changing placement or visibility update the workspace preferences. **Focus** temporarily hides the panels.

The footer shows total CPU utilization and utilization on the rendering adapter. GPU utilization reports the busiest engine on that adapter across processes, and missing counters appear as a dash. Frame timing and path sample progress remain in the viewport. **Diagnostics** shows the effective provider and timings for the last completed frame. [Windows GPU utilization](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)

Dock rectangles and splitters belong to `workspace_layout`. The Outliner owns its controls, search, row drawing, and input translation. The workspace coordinates placement and forwards entity actions to the editing session. Workspace layout is saved with editor preferences and is independent of scene save and undo.
