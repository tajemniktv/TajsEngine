# Asset and level authoring

Select an asset in the Content Browser for quick access in Details. Double-click or press Enter to open its editor in the document tab strip. An asset view can detach into a separate window and dock back into the workspace. Both hosts edit the same project draft. Import a glTF or GLB to create Static Mesh assets, Materials, Texture assets, and a Composition for the source hierarchy. Place an editable copy of a Composition to add its hierarchy. Place a Static Mesh directly to add its geometry. The Lab's Native Textured Level places two entities that share one mesh and material.

Assets have persistent 128-bit IDs. Names and folders organize the library. Moving or renaming a `.tasset` among the project's content roots preserves references. Native Levels open and render after an import source is removed.

The Content Browser can rename or move a folder containing native assets, Levels, and ordinary files. Save pending asset and Level edits before moving such a folder. Native IDs and startup Level selection follow the folder, and asset destinations must remain inside a content root. Duplicate or delete native documents through their own commands. If moving a folder also moves an external import source, use **Relink source** to update its optional reimport path.

## Source import and reimport

An import records its source path, subobject key, importer version and options, import group, and SHA-256 fingerprint of the source file closure. Standalone imports can reimport from the external source. **Import with managed source** copies the glTF/GLB or image into the project's `Sources/Imports/` store. For glTF this includes external buffers and images and preserves their relative layout. Managed source snapshots are separate from native bulk and derived data.

Content Browser imports and source-file drops create new native assets in the selected folder. Importing without a destination uses the project's default asset folders. Reimport preserves the file locations of existing assets. New source objects join the existing folder when the whole import group shares one.

TajsEngine supports paths longer than `MAX_PATH` when Windows has the **Enable Win32 long paths** policy enabled. [Windows long-path requirements](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation)

Use **Reimport** from an imported asset's menu to refresh its import group. Use **Relink source** to select a replacement locator for the same group. Matching objects keep their asset IDs, authored material edits, mesh settings, and slot assignments. Unique glTF names give stable subobject keys. When changed input leaves only an index match, the engine retains the existing asset and reports the ambiguity in the Output Log. Missing source objects are also reported and retained. The CLI accepts `--allow-index-matches` when you have verified those associations.

When reimport would replace an edited Composition hierarchy or its saved source hierarchy is unknown, the editor offers **Preserve**, **Replace**, and **Cancel**. The CLI preserves the hierarchy by default and accepts `--replace-imported-hierarchy` when replacement is intended. Saving the refreshed asset catalog publishes the new provenance alongside the native payloads.

## Ownership and inheritance

| Data | Owner |
| --- | --- |
| Geometry, topology, UVs, named material slots, and shared collision settings | Static Mesh |
| Shading model, PBR parameters, texture references, and binding samplers | Material |
| Parent reference and sparse overrides | Material Instance |
| Encoded pixels, image dimensions, color space, compression, and mip policy | Texture 2D |
| Linear HDR source | Environment Texture |
| Reusable authored hierarchy | Composition |
| Placed entities, hierarchy, components, and world settings | Level |

A Static Mesh Component references a Static Mesh asset by ID. Each named slot can inherit the mesh default or point to a different Material or Material Instance. A Material Instance resolves its parent before applying its overrides. An explicit zero or disabled value overrides inheritance, and a texture can be explicitly cleared. The renderer shares geometry and texture allocations and retains stable entity IDs for picking.

Material assets record the engine's `pbr` shading model. Texture 2D dimensions are available in the asset manifest when the asset has been saved with extent metadata. The Static Mesh inspector can set exact vertex welding for the next reimport and adjust the padding in meters used for shared bounds collision. A Static Mesh Component controls whether its placement participates in collision.

Create or update a Composition from a selected hierarchy. A Composition can contain a reusable object or a spatial group of entities. Edit its hierarchy, transforms, components, and material assignments through the same Outliner and Details controls as a Level. Editable-copy placement remaps entity IDs and parent links while retaining mesh and material references. Definition edits are available to future placements.

Entities can carry static mesh, light, camera, environment, collider, and script components. Camera, directional light, and environment components can be selected as the level defaults. Collider dimensions use meters. Collider and script components persist authored data and references for future physics and gameplay runtimes. Skeletal meshes, animation, terrain, particle systems, audio, and node-based material authoring are future capabilities.

## Persistence and derived data

The `.tproject` descriptor identifies the project and its startup Level by ID. By default, `Content/` holds `.tasset` documents and newly created Levels go in `Content/Levels/`. The descriptor can specify multiple project-relative `content_roots` and a `levels_root` for newly saved Levels. Levels can be moved or renamed anywhere within these roots without changing their IDs. A duplicate gets a new Level ID and retains the original asset references. Deleting the startup Level requires a saved replacement. These documents are versioned UTF-8 JSON. Large mesh and image payloads live in the project-owned `Bulk/` directory, addressed by content hash. Keep the descriptor, configured content and Level directories, and `Bulk/` together when copying a project. `Sources/` is a conventional location for optional original imports. Asset and Level metadata can be indexed with the bulk directory offline. The editor loads payloads for placed content, asset inspection, and visible thumbnails as needed. The file-based authoring tools and capture load the payload closure they need.

Asset, entity, and project settings edits share project undo and redo. **Save Document** writes the focused document and the dependencies it needs for a valid saved state. **Save All** writes all dirty Level drafts, assets, and project settings in one transaction. Native project saves validate affected references, detect stale edits, and recover interrupted file transactions when reopened. **Find references** opens a results pane with dependent assets and the owning Level, entity, and field for Level references. Select a row to inspect the asset or open the Level and select the entity. Open drafts take precedence over their saved Levels. Saves reject a material slot removal while a placement in a Level or reusable composition still assigns to that slot. Saving the mesh and repaired assignments in one transaction is supported.

The **Derived Data Cache** section in **Editor Preferences** controls the cache location, disk budget, usage, enable state, and clearing. The default global budget is 4 GiB. `TAJSENGINE_DERIVED_DATA` overrides the location for the process. Within a process, simultaneous requests for the same decoded texture or derived product share the in-progress result when they use the same enabled cache and budget. Clearing derived products leaves the project's `Bulk/` intact.

## Command line

The CLI and the editor share the project authoring session, asset registry, property validation, and save operations. `--list-properties` lists entity and material properties with their units. `--list-assets` prints stable IDs, types, revisions, and dependencies as tab-separated data.

```powershell
TajsEngine --project Study/Study.tproject --init-project Study
TajsEngine --project Survey/Survey.tproject --init-project Survey --content-root Assets --content-root Shared --levels-root Maps
TajsEngine --project Study/Study.tproject --import-asset Chair.glb --list-assets
TajsEngine --project Study/Study.tproject --import-asset Chair.glb --import-destination "Content/Furniture"
TajsEngine --project Study/Study.tproject --import-asset Room.gltf --managed-source
TajsEngine --project Study/Study.tproject --reimport-asset COMPOSITION_ID
TajsEngine --project Study/Study.tproject --relink-source COMPOSITION_ID Moved/Room.gltf
TajsEngine --project Study/Study.tproject --set-asset-property MATERIAL_ID roughness 0.45
TajsEngine --project Study/Study.tproject --set-asset-property MESH_ID geometry.weld_vertices true
TajsEngine --project Study/Study.tproject --find-references ASSET_ID
TajsEngine --project Study/Study.tproject --place-asset COMPOSITION_ID --open Study/Content/Levels/Main.tlevel --save-level Study/Content/Levels/Main.tlevel
```

For a native project from the earlier layout, move `Levels/` into `Content/` and rename `.tajs-bulk/` to `Bulk/`. Level and asset references continue to resolve by ID. Keep any original sources at their recorded paths if you plan to reimport them.

## Render settings

Open **File → Project Settings** to edit project defaults, create or rename quality profiles, and select the active profile. Valid changes take effect in the project draft and participate in Undo. Use **Save Document** for Project Settings or **Save All** for pending Level and asset edits as well.

Levels use the active quality profile, followed by project defaults and engine defaults. Project Settings shows the effective source for each value. **Override** pins the value in the layer you are editing. **Reset** removes it from that layer so it follows inheritance again. Camera optics, Environment properties, and light settings belong to their authored components. The Lab uses its project defaults and passes workload-specific sampling options to captures.

Viewport preview choices and capture switches are session values. Use `TajsEngine --open Study/Study.tproject --list-render-settings` to inspect effective authored values and their scopes. The CLI and editor use the same setting keys, value validation, and reset behavior. Move settings from the former `.tlevel` `settings.render` object to the owning project defaults or a quality profile before opening a Level that still contains that field.

`TajsEngine --list-setting-schema` lists the known render, Editor Preference, and Engine Preference keys, with types, defaults, units, constraints, allowed scopes, and restart requirements. Personal editor settings stay in `settings.ini`. Engine cache preferences stay in `engine-preferences.json`, and the cache directory can be overridden for a process with `TAJSENGINE_DERIVED_DATA`. Platform and build scopes are available for settings owned by future target consumers.

```powershell
TajsEngine --project Study/Study.tproject --set-render-setting ao_radius_m "50 cm"
TajsEngine --project Study/Study.tproject --set-render-setting exposure_ev 1
TajsEngine --project Study/Study.tproject --reset-render-setting exposure_ev
```
