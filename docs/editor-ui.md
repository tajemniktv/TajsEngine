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

Launching the editor without a project opens an untitled Level. Save it to create a project descriptor and its first Level under `Content/Levels`. The workspace prompts for unsaved changes when leaving a project. **Save** completes the requested action only if saving succeeds, **Discard** proceeds without saving that scope, and **Cancel** or Escape keeps the current session.

## Commands and selection

`editor/editor_commands.cpp` describes actions and labels. `editor/editor_shortcuts.cpp` maps Win64 host keys to those actions. Global shortcuts, viewport shortcuts, buttons, menus, and semantic widget actions share the same action IDs. The editing session manages drafts and history and sends authored mutations through the shared authoring API.

The Outliner and viewport share one entity selection. Entity IDs identify the target and array positions are resolved against the current Level. The Details panel, Outliner highlight, and viewport outline follow the same selection. Hiding an entity in the viewport is a local display action. It can leave that entity selected in the Outliner. Switching Levels clears selection, and undo or redo restores the selection stored with the edit.

While a text input is focused, Ctrl+Z edits its buffer. Outside text inputs, Ctrl+Z and Ctrl+Y operate on the open project's authoring history. Undo and Redo are also available under **File**.

The axis marker in the lower left shows the camera's orientation in world space. Choose **Move** (**G**), **Rotate** (**R**), or **Scale** (**T**) and drag an axis or ring. In Move, the center handle translates in the selected XZ plane. In Scale, the center handle scales all axes. **World / Local** (**L**) selects the axes. **Snap** (**X**) applies increments of 0.25 m, 15 degrees, and 10 percent to the drag. A completed drag is one undo step.

Details exposes parent-local position, XYZ rotation in degrees, and entity scale. These transforms affect descendants. The mesh-local scale control affects only a Static Mesh Component's geometry. The editor preserves shear in the stored affine basis, including shear introduced by preserving world transforms when reparenting. Reflections are displayed as signed Z scale. The viewport overlays stay out of PNG and offscreen captures.

## Property editing and transactions

`engine/scene/material_properties.h` maps each stable `MaterialProperty` to its authored name, label, value kind, unit, and validation range. `material_edit` owns property availability, validation, and override changes. Editors should use these definitions when creating rows and submit edits through the scene authoring functions.

Details shows entity transforms, attached components, and material slot assignments. Open an assigned Material or Material Instance to author its surface properties. Opening or closing a group is local UI state and leaves Level history intact.

**Surface**, **Optics**, and **Textures** share a scrollable inspector. Normalized values such as roughness and metallic offer sliders and precise numeric input. Lavender labels mark overrides. Texture bindings have direct **Choose**, **Clear**, and **Reset** controls.

Color fields expose linear RGB numbers and a display-space swatch. Click the swatch to open the TajsUI color editor. The linear channels retain HDR values. Distance fields follow the editor's units preference.

Numeric and color channel fields commit on Enter or focus loss and restore their last accepted value with Escape. Invalid values leave the document untouched and report the validation error in the editor status. A value with no effective change adds no undo entry. Texture pickers and boolean edits use the same scene publication and history path.

Inspector edits carry the Level session and, for entity fields, the target ID. The editing session stages authored changes, publishes them to the renderer as needed, and records accepted edits in shared engine history. A viewport drag previews the transform, commits once when released, and rolls back on Escape or canceled capture. Switching Levels keeps their drafts and history in the open project. Undo or redo opens the Level affected by the edit. An asterisk marks a Level with unsaved edits. **Save project** publishes all dirty Levels, assets, and project settings together. Closing or reopening the project ends that editing session.

### File-based authoring

`scene::PropertyEdit` addresses an entity and a stable property key. `--list-properties` prints supported keys, types, units, and reset availability as tab-separated columns. Use `--set-property ENTITY KEY VALUE` to edit a level entity. Enter boolean values as `true` or `false`. Use `--reset-property ENTITY KEY` for resettable fields. Edit the material assigned to a mesh slot with the asset inspector or `--set-asset-property ASSET_ID KEY VALUE`.

Both edit flags can appear in the same batch, and edits apply in command-line order. If any edit fails, the destination is left untouched. Use `--open` for the source and `--save-level` for the destination.

## Workspace docking

Use the **Layout** menu in the title bar to place the Outliner and Details in either side dock. **Scene settings** opens from the same bar. Content shows asset cards in the bottom drawer and a list in a side dock. The drawer strip switches between **Content**, **Output Log**, and **Diagnostics**. With Outliner active on the left, the bottom drawer spans both the Outliner and the viewport. Resizing, selecting a side dock tab, and changing placement or visibility update the workspace preferences. **Focus** temporarily hides the panels.

The footer shows total CPU utilization and utilization on the rendering adapter. GPU utilization reports the busiest engine on that adapter across processes, and missing counters appear as a dash. Frame timing and path sample progress remain in the viewport. **Diagnostics** shows the effective provider and timings for the last completed frame. [Windows GPU utilization](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)

Dock rectangles and splitters belong to `workspace_layout`. The Outliner and Content drawer realize only visible rows or cards with overscan. The Content drawer generates cached display thumbnails through a separate preview camera and lighting context. These previews do not use the scene renderer or reset its history. Workspace layout is saved with editor preferences independently of scene save and undo.
