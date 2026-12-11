# Editor UI

The Win64 editor uses [TajsUI](../reference/tajs-ui.md) with Catppuccin Frappé styling. The main workspace and floating document windows each present through their own swap chain on the shared D3D12 device. File selection uses the Windows file picker.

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

Use the shared TajsUI button, numeric field, slider, and disclosure widgets. They handle focus, Tab traversal, and keyboard activation. Reserve dropdowns for choosing between options. Display editable values in labeled rows with scrollable groups.

## Documents and windows

Open a Level or asset from Content, or use the cog to open Settings. Each opens as a document tab and reuses its existing view. Drag a tab away from its strip to open a floating window. Drag the floating document tab or its title bar onto **Documents** to dock it. Drag the title bar of a floating Outliner, Details, Content, Output Log, or Diagnostics panel to dock it on a compatible side or in the drawer.

The card beside the pointer shows the dragged tab or asset and the action available at the current destination. Docking and asset targets highlight as you enter them. Assets can cross editor windows, including from floating Content to a Level viewport. Press **Escape** to cancel a drag.

**Save** (Ctrl+S) saves all pending project changes, including Levels, assets, and project settings. The status bar shows **Saved** or **Unsaved (N)**, counting an action once even when it affects several documents. An asterisk marks each dirty document. Imports and reimports save their native assets and required dependencies on completion when a project is open.

Closing a dirty document prompts for **Save**, **Discard**, or **Cancel**. A failed save keeps the document open. Discard restores its saved state or removes an unsaved document, provided the other drafts stay valid. Closing the final document leaves an empty workspace. Leaving the project prompts separately for all pending changes.

Launch with `--editor` to start with an untitled Level. The first save creates a project descriptor and a Level under `Content/Levels` while keeping the current view, selection, and Undo and Redo history.

If the startup Level is missing, open a saved Level from Content or create and save a new one. Use the Level's **Set as Startup Level** action in Content to select it for future opens.

## Commands and selection

**Settings → Editor → Keybinds** lists the default and effective shortcut for each action. Search by action or scope. Choose the effective shortcut to capture a replacement, use Clear to unbind it, or use Reset to restore its default. Apply writes personal preferences. Conflicts in overlapping scopes are shown before a replacement takes effect.


`editor/editor_commands.cpp` describes actions and labels. `editor/editor_shortcuts.cpp` maps Win64 host keys to those actions. Shortcuts, menus, semantic widget actions, and native window commands enter the same ordered command queue. Commands carry their document or view target. The host resolves the target before mutating drafts through the project authoring session.

The Outliner and viewport share the current Level or Composition view's entity selection. Entity IDs identify the target in that document's resolved graph. Linked members have stable resolved IDs and an owning instance/source path; edits are stored in the authored document as local overrides. The Details panel, Outliner highlight, and viewport outline follow the selection. The Outliner eye hides an entity and its descendants in this editor viewport. **Visible** in the Static Mesh Component is authored and applies to saved Levels and captures.

While a text field has focus, Ctrl+Z and Ctrl+Y edit its buffer. Outside text inputs, they undo and redo authoring transactions across the project. Each transaction records its changed documents. If an undo or redo makes a closed document dirty, its view opens as a background tab. Undo and Redo are also available under **File**.

The axis marker in the lower left shows the camera's orientation in world space. Choose **Move** (**G**), **Rotate** (**R**), **Scale** (**T**) or **Combined** (**U**). In Combined, drag a line to move, a ring to rotate or an endpoint to scale. The Move and Combined center handles translate in the selected XZ plane. The Scale center handle scales all axes. **World / Local** (**L**) selects the axes. **Snap** (**X**) applies increments of 0.25 m, 15 degrees, and 10 percent to the drag. A completed drag is one undo step.

Details exposes parent-local position, XYZ rotation in degrees, and entity scale. Drag a numeric field horizontally to preview a change, and hold Shift for fine adjustment. Release to record one undo step. Escape or lost capture restores the previous value. Click for exact text entry. These transforms place the entity's components and affect descendants. Cameras, spotlights and directional lights aim along their entity's local +Z axis. Put a component on its own child entity when it needs an independent pose or scale. The editor preserves shear in the stored affine basis, including shear introduced by preserving world transforms when reparenting. Reflections are displayed as signed Z scale. The viewport overlays stay out of PNG and offscreen captures.

Viewport navigation and camera bookmarks belong to the Level view. Activating a Camera changes the authored Level camera used for offscreen captures. **Look through camera** copies the selected Camera's current view to the viewport. **Align camera to viewport** edits the selected Camera entity's transform and keeps its authored lens settings.

Choose **File → Open another viewport** to open a floating view of the current Level. It starts at the same camera and can navigate, change its output, and resize independently. Both views show edits to the same Level and assets. Closing one view keeps any unsaved Level changes available in the other.

## Property editing and transactions

`engine/assets/material_properties.h` maps each stable `MaterialProperty` to its authored name, label, value kind, unit, and validation range. `material_edit` owns property availability, validation, and override changes. Editors should use these definitions when creating rows and submit edits through the project authoring session.

**Add entity** makes a new entity from a template. **Add component** attaches a capability to the selected entity while keeping its ID and transform. An entity can carry one component of each family. The light variants share one Light component slot. Details shows attached components in collapsible sections. Open an assigned Material or Material Instance to author its surface properties. Opening or closing a section is local UI state and leaves Level history intact.

**Add → Primitives** provides Box, Plane, Sphere, Cylinder, Cone, Capsule, and the legacy Column. Creation selects the new entity and prepares its shared mesh and default Material automatically. Adding from an entity's context menu creates a child at that parent's local origin. Root creation uses the viewport placement point with ground clearance. Primitive meshes and the default Material retain stable IDs after rename or move; creating another placement reuses them. Deliberately edited built-in geometry is preserved instead of being overwritten.

| Primitive | Default dimensions | Origin |
| --- | --- | --- |
| Box | 1 × 1 × 1 m | Center |
| Plane | 1 × 1 m in XZ | Center |
| Sphere | 1 m diameter | Center |
| Cylinder / Cone | 1 m diameter, 1 m height | Center |
| Capsule | 1 m diameter, 2 m total height | Center |
| Legacy Column | 1 m diameter, 1.8 m height when created | Base |

The legacy Column keeps its existing entity scale `(0.5, 1.8, 0.5)` on a 2 m diameter, 1 m high mesh.

Expand an Outliner entity to see its child entities and component rows. Selecting a component row selects its owning entity and focuses that component's section in Details. A component row has no separate transform or persistent identity. Delete on a selected component removes that component; entity deletion acts on the entity selection. The same selection behavior applies inside dedicated Composition editors and to linked members in Levels.

The material editor places texture bindings beside their related **Surface** and **Optics** parameters. The texture picker assigns, clears or resets the reference. Use the adjacent UV control for sampling options. Numeric properties such as roughness and metallic use precise text input. Lavender labels mark overrides.

Material color fields show linear RGB numbers and a display-space swatch. Click a color field to enter its linear RGB channels. Emission retains HDR values. Distance fields follow the editor's units preference.

Numeric fields commit on Enter or focus loss and restore their last accepted value with Escape. Color entry dialogs use **Apply** to commit or **Cancel** to discard their changes. Save and Close process pending field edits before examining the draft. Invalid values report the validation error in the editor status. A value with no effective change adds no undo entry. Texture pickers and boolean edits use the same authoring transaction path.

Details edits carry the document identity and, for entity fields, the target entity ID. The project authoring session validates and commits the draft. The renderer consumes the committed changes that affect its view. A viewport drag previews the transform, commits once when released, and rolls back on Escape or canceled capture. Closing or reopening the project ends that project authoring session.

### File-based authoring

`scene::PropertyEdit` addresses an entity and a stable property key. `--list-properties` prints supported keys, types, units, and reset availability as tab-separated columns. Use `--set-property ENTITY KEY VALUE` to edit a level entity. Enter boolean values as `true` or `false`. Use `--reset-property ENTITY KEY` for resettable fields. Edit the material assigned to a mesh slot with its dedicated asset editor or `--set-asset-property ASSET_ID KEY VALUE`.

Use `--open FILE --list-entities` to list the resolved hierarchy, including selectable linked children and their source paths. Mix `--set-property`, `--reset-property`, `--revert-composition ENTITY`, and `--detach-composition ENTITY` to edit a Level in command-line order. Reset restores a built-in property default; Revert restores Composition inheritance for a member, or all instance overrides when its root is selected. Detach acts on the owning linked instance. Use `--open` for the source and `--save-level` for the destination. Saving to a new path writes a new Level with its own identity. Multiple `--set-asset-property` arguments use one asset batch. Each batch is validated before writing its destination.

## Workspace docking

Drag Outliner and Details tabs onto either side of the viewport or onto a side dock's tab strip. Content can also dock in the bottom drawer. Place Content, Output Log, and Diagnostics in the same drawer area and switch between them from the drawer strip. Drag a tab onto another tab to reorder it. Drag a divider to resize the area. **Focus view** temporarily hides the panels. The Preferences menu can restore the default layout.

The footer shows total CPU utilization and utilization on the rendering adapter. GPU utilization reports the busiest engine on that adapter across processes. The viewport displays editor presentation FPS, completed renderer GPU time and sample progress for both Path Lighting and Path Reference separately. The editor frame limit caps each window's presentation rate, including frames that only update the UI. **Diagnostics** shows the effective provider and timings for the last completed frame. [Windows GPU utilization](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)

The top-right cog opens **Settings**. Its **Editor** tab (Ctrl+,) manages personal preferences and local cache settings through Apply. Its **Project** tab is available when a project is open. Edits take effect immediately and participate in the project-wide Save, Undo, and Redo commands. The reset icon appears when a value differs from its default. The project settings reference covers categories, supported methods, storage, and migration. [Project render settings](../reference/project-render-settings.md)

**Distance units** in the **Editor** tab defaults to meters. Choose meters, centimeters or millimeters and select **Apply**. Enter a plain number in distance fields using the unit shown beside them. This preference is saved locally and leaves authored distances and project history intact.

Project Settings separates **Primary visibility** (Raster, Visibility buffer or Software rays) from **Lighting transport** (Composable lighting or Path lighting). Its **Path transport** category exposes the shared sample limit, samples per frame, bounce limit and continuous accumulation, plus ordinary Path lighting's display denoising. Interactive paths default to 32 samples, three bounces and one sample per frame; enable continuous accumulation to refine beyond the finite limit. Offscreen CLI captures always use a finite budget, and denoising preserves raw path radiance. [Renderer modes and controls](../reference/renderer-port.md)

The viewport's **Reference** command is a temporary per-view override. It preserves the previous ordinary output and the project's method selections. Selecting it again restores that output. Reference uses raw path accumulation, bypassing display denoising, TAA, FSR and frame generation, while sharing the project's path budget. Choosing another output leaves Reference without changing Project Settings.

Static views stop recording scene frames after their path budget or active probe and TAA updates finish. Opening and closing **Output** reuses a settled viewport image without changing its extent or sample count. Selection updates display overlays without resampling the scene. Camera movement, authored changes, animation, and sky playback request new scene frames as their inputs change. **Continuous accumulation** lets a path view keep refining a static image. Minimized windows suspend viewport updates until restored.

The viewport camera button opens two PNG actions. **Save Snapshot PNG** (F12) saves the next frame. **Export Converged PNG** freezes the current viewport camera, size, scene and render settings, then saves after the configured finite path sample limit and applicable probe and temporal refinement finish. Both exports omit editor overlays. Use **Cancel Converged Export** in the camera menu to stop an export in progress.

Dock rectangles and splitters belong to `workspace_layout`. The Outliner and Content drawer realize only visible rows or cards with overscan. Workspace layout is saved with editor preferences independently of Level save and undo.

## Content and asset documents

Content starts at the project's first content root. Use the folder tree to switch roots or browse folders, click a breadcrumb to jump to an ancestor, or use the mouse's Back and Forward buttons to retrace visits. Search within the current folder and its descendants. The **…** menu contains filters, name sorting, grid and list views, and thumbnail size. Double-click or press Enter to open an entry. Right-click an entry for its file or asset actions, or right-click empty space to create a folder, create an asset, or import. Native Level moves and renames preserve identity, while duplicates get a new Level ID. Right-click a saved, non-startup Level and choose **Set as Startup Level** to change which Level opens next time the project is opened. Content labels the current choice **Startup Level**. This updates the project descriptor immediately without switching tabs, saving Level edits, or changing either Level file. Deleting the startup Level still requires selecting a replacement.

Choose **Refresh content** in the **…** menu to pick up changes written by another editor or the command line. A changed saved snapshot reloads open documents by ID, closes views for deleted documents, and resets project undo history. If the project has unsaved drafts, Refresh reports a conflict and keeps the drafts and history.

Save drafts before renaming or moving a folder that contains native documents. Open Levels and native asset references follow the move. Use the individual asset and Level commands to duplicate or delete native documents. A source file moved with its folder may need **Relink source** before reimport.

In Content, right-click an entry or focus it and press **Shift+F10** or the **Menu** key to open its actions. **Space** selects the focused entry; the toolbar's **Actions** button opens the same menu for a single selected item in the current results. Filtering the item out disables Actions until it is visible again. **Escape** closes the menu and returns focus to the control that opened it.

Drag an asset from Content to see its thumbnail and the drop action. A mesh or Composition shows a placement outline in the Level viewport. Materials preview on the hovered mesh surface or material slot. Textures preview on compatible bindings, and environment textures preview in the Level viewport or an environment slot. Drop to apply the edit, or press Escape to cancel. Drag an Outliner entity onto another entity to reparent it while retaining world placement. Content accepts source-file drops from Windows for glTF, GLB, OBJ, static FBX, and supported images.

Composition assets offer **Place linked instance**. Selecting a linked instance or member exposes its **Source**, **Edit source**, **Revert overrides**, and **Detach instance** actions in Details and the Outliner context menu. **Edit source** opens the dedicated source Composition editor. **Revert overrides** clears a selected member's local property overrides; on the authored instance root it clears all of that instance's overrides. Root name and placement stay local. **Detach instance** bakes the outer authored instance containing the selection into ordinary local entities, preserving shared mesh and material references.

Use Details to edit the selected entity and its material overrides. Mesh and material pickers offer search and thumbnail previews. Open a Composition to edit its hierarchy, transforms, components, and materials with the shared Outliner and Details controls. Click its preview to select an entity, or use the Outliner to add, delete, reparent, and hide entities. Linked placements follow their source definitions while preserving explicit local property overrides. Source changes do not dirty dependent Level documents. Adding, deleting, or reparenting inherited entities requires editing the source or detaching the instance; ordinary local entities retain their existing editing behavior.

Asset documents render live at the viewport size. Drag to orbit a mesh, Material sphere, or Composition and use the mouse wheel to zoom. Texture documents display the source image at its aspect ratio, with drag to pan and the mouse wheel to zoom. **Frame** resets the view. Asset edits and dependency edits refresh the live preview. Level and asset tabs release their view-specific render resources after five seconds in the background and rebuild them on activation using the saved view state. The Content Browser uses the bounded thumbnail cache.

In a Composition viewport, left-click selects an entity and right-drag orbits the view. The mouse wheel zooms; **Frame** or **F** refits the view. Source changes preserve the current preview camera. Empty and light-only Compositions can be opened and edited without creating a placeholder mesh.

### Opening assets

A Content Browser click selects an entry without changing the document or Details
panel. Activation opens the asset document. Clicking the mesh name in Details, **Open assigned material**, or a
dependency entry navigates to that exact
document. Property edits and Save use that document's existing view and draft;
there is no separate asset editing mode in Level Details.

## Ownership checks

- `editor.document_views` checks that normal document opens reuse a view, rehosting preserves its identity, and closing the last view leaves an empty host.
- `scene.project_authoring_session`: project operations without a window or renderer, targeted saves, project-wide history, stable IDs on moves, and dependency-aware commits.
- `scene.composition_instances`: source propagation, local override intent, nested assemblies, stable resolved IDs, detach/revert, source-only saves, and coherent dependency saves.
- `editor.command_queue`: dialog ordering and rejection of commands queued for an earlier project.
- `editor.material_pending_save` (interactive): Browser selection stays separate from editor activation; one Save persists pending text from either host; Cancel, Discard, and Save-close target the Material without writing the Level.
- `editor.composition_authoring` (interactive): component selection, pending Details edits followed by a gizmo drag, source edits in docked and detached hosts, local overrides, reopen, Revert, and Detach use an isolated project.
- `editor.cross_window_drag` uses Windows mouse input to float and redock a document tab, check native preview positioning and focus, and drag an asset from floating Content into the main Level viewport.
- `editor.multi_viewport` runs two real Level windows on hardware and reads native frame records to verify settled image reuse, animation and pause, minimize and restore, independent camera and resize, and shared asset edits and drafts.

The script runner supports `wait-for WIDGET FIELD VALUE` for semantic widget conditions and `wait-state FIELD COMPARISON VALUE` for telemetry conditions. Both yield to the ordinary editor loop, poll at 16 ms intervals, and fail after 30 seconds with the current value. Telemetry comparisons share `assert-state` syntax, including saved `$variables`; `probes_pending` and `temporal_pending` expose the active view's remaining refinement work. Renderer authoring checks wait for actual completion before asserting that popup and selection changes preserve scene-frame and sample counts.

For externally collected screenshot evidence, follow `snapshot LABEL` with `wait-file PATH`. The script continues the normal event loop while waiting for a regular acknowledgment file, polling at 16 ms intervals with a 30-second timeout. The external collector must use a fresh path for each checkpoint and create the acknowledgment only after the verified image has been saved. This prevents subsequent scripted actions or shutdown from racing the screenshot.

Run `python tools/validation/explore_editor.py <TajsEngine.exe> --artifacts <new-directory>` to explore a model import, placement, edit, save, reopen, and native tab rehosting. Use an idle Windows desktop with room for two editor windows. The runner creates a project and profile for each pass, scopes input to windows owned by the launched editor, and stops on ambiguous controls, loss of foreground ownership, repeated no-progress, or a time or action limit. Its report links to the executable and fixture hashes, Windows UI Automation observations, action trace, and verified client screenshots.

The default comparison uses UI Automation Invoke and Value where available in one pass, and native mouse and keyboard in the other, starting with an already open file picker. In both passes the tool reads the semantic tree before choosing the next action. Native input covers the stock file picker, viewport placement in the native pass, and tab dragging and keyboard routing in both passes. The prototype uses the existing desktop provider and input driver. Keep deterministic regressions in the script and CTest workflows.

Mixed-DPI hosting requires a desktop with differently scaled displays. The native drag workflow covers the active display's scale and Windows capture and focus routing.
