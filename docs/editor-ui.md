# Editor UI

The Win64 editor uses native windows and controls with Catppuccin Frappé styling. Keep related properties visible together, name a command for what it does, and make the same action available wherever it is needed. The material inspector and save prompt apply the grouping and messaging patterns from Unity Editor Foundations. [Content organization](https://www.foundations.unity.com/patterns/content-organization) · [Errors and messaging](https://www.foundations.unity.com/patterns/errors-and-messaging) · [Windowing](https://www.foundations.unity.com/patterns/windowing)

## Design tokens and components

`editor/editor_theme.h` owns the palette and reusable Win32 drawing functions.

| Token | Value | Use |
| --- | --- | --- |
| Canvas / chrome / panel | `#232634` / `#292C3C` / `#303446` | Workspace background, toolbars, and panel surfaces |
| Field / border / selected | `#414559` / `#51576D` / `#626880` | Inputs, separators, and pressed or highlighted rows |
| Text / muted | `#C6D0F5` / `#A5ADCE` | Labels and secondary text |
| Accent / live / warning | `#CA9EE6` / `#81C8BE` / `#EF9F76` | Primary actions and focus, live status, and warnings |
| Type | Segoe UI Variable, 15 px body and headings, 17 px title | Regular body, semibold headings and title at 96 DPI |
| Spacing | 4, 8, 16 px | Tight gaps, standard control padding, section spacing |
| Control height / corner diameter | 28 / 12 px | Standard control geometry at 96 DPI |

Use `theme::paint_button` for owner-drawn native buttons. The painter handles the states for primary, selected, pressed, focused, and disabled controls. Preserve native focus, Tab traversal, and keyboard activation when providing custom paint. Reserve dropdowns for choosing between options. Display editable values in labeled rows, with related rows in scrollable groups.

Use `ask_to_save` for an unsaved document or catalog. **Save** completes the requested action only if saving succeeds, **Discard** proceeds without saving that scope, and **Cancel**, Escape, or closing the prompt keeps the current session. File pickers stay on the OS file-dialog path.

## Commands and selection

`editor/editor_commands.cpp` describes commands with an `Action`, menu label, scope, and optional keyboard binding. Workspace accelerators and viewport shortcuts resolve to the same actions as buttons and menus. Add a binding or menu label there when extending a shared command. The workspace translates control notifications into events. The editing session dispatches them and owns the effect.

The Outliner and viewport share one entity selection. Entity IDs identify the target and array positions are resolved against the current document. The directional light has its own selection state. The Details panel, Outliner highlight, and viewport outline follow the same selection. Hiding an entity in the viewport is a local display action. It can leave that entity selected in the Outliner. Switching scenes clears selection, and undo or redo restores the selection stored with the edit.

While a text input is focused, Ctrl+Z edits its buffer. Outside text inputs, Ctrl+Z and Ctrl+Y operate on scene history. Toolbar Undo and Redo operate on scene history.

## Property editing and transactions

`engine/scene/material_properties.h` maps each stable `MaterialProperty` to its authored name, label, value kind, unit, and validation range. `material_edit` owns property availability, validation, and override changes. Editors should use these definitions when creating rows and submit edits through the scene authoring functions.

**Surface**, **Optics**, and **Textures** group related material rows and each remember their own scroll position. Lavender labels mark overrides. Textures offer image selection, clearing, or restoring the inherited binding in each row. Color channels use linear RGB, and distance fields follow the editor's units preference.

Numeric and color channel fields commit on Enter or focus loss and restore their last accepted value with Escape. Invalid values leave the document untouched and report the validation error in the editor status. A value with no effective change adds no undo entry. Texture pickers and boolean edits use the same scene publication and history path.

Inspector edits carry the scene session and, for entity fields, the target ID. A queued edit from a previous scene or stale selection is dropped. The editing session validates a staged document, publishes it when the renderer needs new scene data, and records one history entry for an accepted edit. A viewport drag previews movement, commits once when released, and rolls back on Escape or canceled capture. The saved revision identifies the history state on disk, so undoing back to that state clears the unsaved marker.

## Workspace docking

Use the **Layout** menu to place the Outliner and Details in either side dock. Content can also use the bottom drawer. Panels sharing a side have tabs and a shared splitter. The bottom drawer shows Content or Output Log. Resizing, selecting a dock tab, and changing placement or visibility update the editor's workspace preferences. **Focus** temporarily hides the panels. Resetting the layout puts the Outliner on the left and Details on the right, with Content and Output Log closed.

Dock rectangles and splitters belong to `workspace_layout`. The workspace owns panel controls and arranges the same instances as placement changes. Workspace layout is saved with editor preferences and is independent of scene save and undo.
