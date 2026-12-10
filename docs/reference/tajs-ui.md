# TajsUI

TajsUI is a retained widget system in [engine/ui](../../engine/ui/). A host owns a tree, routes input, and gives it the available client rectangle in device-independent pixels. The tree measures and arranges its widgets, and records an ordered draw list of rectangles, image quads, and text runs. The presentation backend supplies image textures and maps device-independent pixels to the swap chain. Each draw command carries its intersected clip, and image commands retain their original geometry and UVs when clipped.

## Layout and styling

**Row** and **Column** use desired sizes along their primary axis. Positive weights distribute spare space up to each child's maximum. **Overlay** stacks children in paint order. **Grid** arranges equal tracks with a configurable column count. **ScrollView** measures its children along the scroll axis and clips to its inner rectangle. **Splitter** divides its rectangle between two children and restores its starting position when a drag is canceled. **DockPanel** reserves edge slots and places fill widgets in the remaining area. **Absolute** accepts a child rectangle relative to the parent's inner rectangle.

Widget paint callbacks consume theme tokens. They receive the arranged bounds and record commands in display space. Texture tokens remain opaque to the tree. The host can use a different texture for each frame without changing the identity of the image widget.

Use `visible_items` with a fixed row height to realize only the visible rows and any desired overscan. Asset grids can virtualize their rows and place a fixed number of assets in each realized row. Use per-item IDs from the underlying model so input state follows the item when the realized range changes.

The `engine/ui/controls` layer builds on the tree with editable fields, sliders, scrollbars, popup menus, dialog barriers, and tab and splitter helpers. Inspector rows determine the scroll extent from their laid-out content. Text fields accept host clipboard callbacks, while the platform supplies the Windows clipboard.

## Gallery

Open **File → TajsUI Gallery** in the editor or run `TajsEngine --ui-gallery`. The catalog opens in a separate session with its own in-memory examples. **Coverage** links to examples for controls, menus, dialogs, layout, scrolling, drag-and-drop, docking and scaling. Use Tab and the arrow keys to inspect keyboard behavior. In **Docking & windows**, drag the sample tab to an edge or outside the window. Drag the floating panel's title bar over **Redock here**, or use its **Redock panel** button. Move the Gallery between monitors to check window DPI. The scaling example also sizes a sample layout at several factors on one display.

Register examples with `Gallery::add` in [gallery_examples.cpp](../../engine/ui/gallery_examples.cpp). Each story supplies a stable ID, display title, coverage text and a builder that uses the production widgets. Keep example state with the builder's owner and give its interactive widgets stable IDs. Use the optional overlay builder for dialogs that span the window. A story may be hosted with or without the catalog.

The Gallery supports `--ui-script` and uses `panel` as the script host for its detached sample. The desktop CTest `ui.gallery` uses that entry point with WARP to check controls and native window rehosting. Use the Gallery for visual and interaction review and run the real editor workflows for project authoring.

## Input and semantics

Pointer hit testing starts at the frontmost eligible widget. Input bubbles toward its ancestors. A handler can take capture for a drag, and subsequent pointer input follows its stable ID. Escape, loss of platform focus, and platform capture loss cancel the drag. Tab walks the enabled, focusable widgets in tree order. A transparent widget can block pointer input for a popup backdrop.

Give interactive widgets stable IDs and explicit roles, labels, values, and supported actions. The tree exposes a snapshot with parent IDs, clipped bounds, enabled state, and focus state. `perform` dispatches supported actions to the same widget bindings used by pointer and keyboard interaction. Hosts can use this interface for inspection and automation. Queue structural tree replacements after event dispatch so the active input route remains valid. Replacing a tree preserves focus and capture where the same enabled ID survives.

### Entity authoring

The Outliner and viewport own entity shortcuts: **Ctrl+D** duplicates the selected authored subtree, **F2** focuses and selects the Name field in Details, and **Delete** removes an entity while preserving its children's world placement. When a component row is selected, Delete removes that component. Text fields retain their editing input. A duplicate is selected and keeps linked Composition references; its creation is one authoring history entry.

**Add component** is available in Details and the entity context menu. The menu disables component families already attached; Static Mesh requires an available mesh asset. Attaching or removing a component commits pending property text first. A newly attached component becomes the selection, and Details scrolls to its section. Selection reveal expands collapsed ancestors and scrolls the Outliner, clearing a search or visibility filter only when it hides the selected row.

Inherited Composition rows expose **Edit source**, **Revert overrides**, and **Detach**. Revert is enabled only when the targeted member has overrides. Parent, Delete, Duplicate, and Add child are disabled for inherited entities, and inherited entities cannot be parent destinations. The authored instance root remains editable. Deleting it removes linked members while preserving local children; detaching gives the inherited members local identities and permits structural edits.

## Invalidation

Layout invalidation requests a new arrangement, paint, and presentation. Paint invalidation requests composition and presentation. Scene and View invalidation are explicit host decisions. UI interactions can reuse the published viewport texture, so opening or scrolling a panel leaves both scene data and temporal history alone. The host acknowledges paint and presentation after using the recorded work.

The Win64 compositor uses DirectWrite to shape text and caches glyph coverage in GPU atlases. It reuses vertex uploads and shader descriptors per command slot. Batches retain painter order and share scissors and texture bindings where adjacent commands agree. The compositor accepts display-space viewport pixels and blends the UI after the scene's display transform. Each Level view limits its own scene submissions to one in flight. Window work can skip upcoming scene samples, and work already submitted to the direct queue completes in order.

## Text and display color

The editable line and the glyph renderer share a DirectWrite layout cache. The line uses layout hit-testing for the caret and selection rectangles and uses shaped clusters for navigation and deletion. The editor shows IME preedit at the insertion point and places the Windows candidate window there. Only a committed result enters the edit buffer. Pressing Enter or leaving a numeric property still follows the editor's authoring transaction.

TajsUI intentionally uses SDR, display-encoded colors with straight alpha. Its palette values, scene preview, and asset previews share the display-encoded target. sRGB asset views are re-encoded after sampling. This preserves the current opaque palette and viewport appearance and keeps application UI outside scene exposure. Linear-light composition would change glyph edges and translucent layers. Evaluate that change with matched screenshot comparisons and an explicit linear composition target when introducing HDR or color-managed output.

## Windows accessibility

The window exposes the retained tree to Windows UI Automation. The provider publishes names, roles, stable IDs, screen bounds, enabled and focused state, and supports Invoke and Value where the widget supports activation or editing. Provider actions enter the same window event loop as editor commands. Editable fields currently expose whole values through Value, with no UI Automation TextPattern for character-level navigation.

## Editor automation

Run `TajsEngine --ui-script steps.tsv` to exercise the editor through semantic actions. The script uses UTF-8 and tab-separated fields. Empty lines and lines starting with `#` are ignored. Commands advance at most once per presented frame so the next step can observe changes queued by the editor.

A scripted run opens its own editor session without taking foreground focus and exits when the script finishes. Edits that need to persist should use the normal Save command. For unattended tests involving preferences or project files, supply a disposable profile and fixture.

| Operation | Fields after the operation |
| --- | --- |
| `snapshot` | Optional label |
| `perform` | Widget ID, action, optional value |
| `click` | Widget ID, optional `left` or `right` |
| `drag` | Source widget ID, destination widget ID |
| `key` | Key name, optional modifiers such as `ctrl` or `ctrl+shift`, optional `handled` or `unhandled` expectation |
| `edit-activate` | Text field ID, replacement text, button ID, optional edit host, optional activation host |
| `assert` | Widget ID, semantic field, expected text |
| `assert-missing` | Widget ID |
| `remember` | Variable name, telemetry field |
| `assert-state` | Telemetry field, comparison, expected integer or `$variable` |
| `wait` | Milliseconds before the next command |

Use a `snapshot` to discover IDs, labels, roles, bounds, values, and supported actions. Semantic assertions accept `role`, `label`, `value`, `enabled`, or `focused`. Actions use the names reported in the snapshot, such as `activate`, `focus`, `set-value`, and `scroll-into-view`. An action queues the same editor operation as the corresponding widget interaction.

`click` and `drag` route pointer input through the retained tree using the centers of visible widget bounds. These operations exercise widget hit testing and drag handlers. Operating system capture and focus behavior still require native-window checks.

`key` sends key-down and key-up through the focused widget's input route. By default the key-down must be handled; an explicit `unhandled` expectation checks that a shortcut is blocked. Use a widget's `focus` action first. Supported names are `A`–`Z`, `0`–`9`, `F1`–`F24`, `Enter`, `Escape`, `Delete`, `Backspace`, `Tab`, `Space`, the arrow names, `Home`, `End`, and `Menu`. Modifiers are distinct `ctrl`, `shift`, and `alt` names joined with `+`; use an empty modifiers field when supplying an expectation for an unmodified key. This exercises retained-tree shortcuts and text editing. It routes through the workspace's popup-menu keyboard handler, but does not synthesize Windows input or an operating-system accelerator.

Telemetry includes `presented`, `scene_frames`, `path_samples`, and `resident_render_views`, the number of Level viewports and asset previews holding their own render resources. Use `eq`, `ne`, `lt`, `le`, `gt`, or `ge` to compare the current value with a constant or a value saved by `remember`. This can verify that opening a menu presents a frame without changing the scene frame count. The harness emits one JSON object per line with the command, line number, and telemetry. A failed assertion or rejected action emits an error with its source line.

The `ui` report includes cumulative workspace rebuild and draw-list time, DirectWrite layout-cache hits and misses, layout creation time, resident glyphs and atlas pages, and CPU and completed GPU compositor time. Divide the cumulative times by their corresponding counts for averages. GPU measurements cover the compositor command interval, including glyph transfers when an atlas grows. They exclude scene rendering and presentation wait time.


The `edit-activate` step sends keyboard editing input and activates the button before the next frame. The text remains pending when the button runs. A host can be `main` or the asset ID of an open detached document. Editing defaults to the main workspace and activation defaults to the edit host. The step exercises the editor's pending-edit queue through semantic actions and synthetic widget keyboard input.

With `-DTAJS_INTERACTIVE_EDITOR_TESTS=ON`, CTest also runs `editor.material_pending_save` on the Windows desktop using Python 3 and WARP. It copies Lab, types a roughness edit and invokes Save once in both hosts, verifies the saved file and two untouched documents, then restarts the Editor to read the saved value back. The run prints the artifact directory and does not use the current project or editor preferences.
