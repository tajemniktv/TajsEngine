# Asset and level authoring

The Content Browser opens asset inspectors in the same Details dock used for entities. Import a glTF or GLB to create Static Mesh assets, Materials, Texture assets, and a Blueprint for the source hierarchy. Place an editable copy of a Blueprint or reusable Scene to add its hierarchy. Place a Static Mesh directly to add its geometry. The Lab's `native-textured` level places two entities that share one mesh and material.

Assets have persistent 128-bit IDs. Names and folders organize the library. Moving or renaming a `.tasset` among the project's content roots preserves references. Native Levels open and render after an import source is removed.

## Source import and reimport

An import records its source path, subobject key, importer version and options, import group, and SHA-256 fingerprint of the source file closure. Standalone imports can reimport from the external source. **Import with managed source** copies the glTF/GLB or image into the project's `Sources/Imports/` store. For glTF this includes external buffers and images and preserves their relative layout. Managed source snapshots are separate from native bulk and derived data.

TajsEngine supports paths longer than `MAX_PATH` when Windows has the **Enable Win32 long paths** policy enabled. [Windows long-path requirements](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation)

Use **Reimport** from an imported asset's menu to refresh its import group. Use **Relink source** to select a replacement locator for the same group. Matching objects keep their asset IDs, authored material edits, mesh settings, and slot assignments. Unique glTF names give stable subobject keys. When changed input leaves only an index match, the engine retains the existing asset and reports the ambiguity in the Output Log. Missing source objects are also reported and retained. The CLI accepts `--allow-index-matches` when you have verified those associations.

When reimport would replace an edited Blueprint hierarchy or its saved source hierarchy is unknown, the editor offers **Preserve**, **Replace**, and **Cancel**. The CLI preserves the hierarchy by default and accepts `--replace-imported-hierarchy` when replacement is intended. Saving the refreshed asset catalog publishes the new provenance alongside the native payloads.

## Ownership and inheritance

| Data | Owner |
| --- | --- |
| Geometry, topology, UVs, named material slots, and shared collision settings | Static Mesh |
| Shading model, PBR parameters, texture references, and binding samplers | Material |
| Parent reference and sparse overrides | Material Instance |
| Encoded pixels, image dimensions, color space, compression, and mip policy | Texture 2D |
| Linear HDR source | Environment Texture |
| Reusable authored hierarchy | Blueprint or Scene |
| Placed entities, hierarchy, components, and world settings | Level |

A Static Mesh Component references a Static Mesh asset by ID. Each named slot can inherit the mesh default or point to a different Material or Material Instance. A Material Instance resolves its parent before applying its overrides. An explicit zero or disabled value overrides inheritance, and a texture can be explicitly cleared. The renderer shares geometry and texture allocations and retains stable entity IDs for picking.

Material assets record the engine's `pbr` shading model. Texture 2D dimensions are available in the asset manifest when the asset has been saved with extent metadata. The Static Mesh inspector can set exact vertex welding for the next reimport and adjust the padding in meters used for shared bounds collision. A Static Mesh Component controls whether its placement participates in collision.

Create or update a Blueprint or Scene from a selected hierarchy. A Blueprint is a reusable object definition. A Scene is a reusable spatial composition. Both use the same entity graph. Editable-copy placement remaps entity IDs and parent links while retaining mesh and material references. Definition edits are available to future placements.

Entities can carry static mesh, light, camera, environment, collider, and script components. Camera, directional light, and environment components can be selected as the level defaults. Collider dimensions use meters. Collider and script components persist authored data and references for future physics and gameplay runtimes. Skeletal meshes, animation, terrain, particle systems, audio, and node-based material authoring are future capabilities.

## Persistence and derived data

The `.tproject` descriptor identifies the project and its startup Level by ID. By default, `Content/` holds `.tasset` documents and `Content/Levels/` holds `.tlevel` documents. The descriptor can specify multiple project-relative `content_roots` and a `levels_root` for newly saved Levels. These documents are versioned UTF-8 JSON. Large mesh and image payloads live in the project-owned `Bulk/` directory, addressed by content hash. Keep the descriptor, configured content and Level directories, and `Bulk/` together when copying a project. `Sources/` is a conventional location for optional original imports. Asset and Level metadata can be indexed with the bulk directory offline. The editor loads payloads for placed content, asset inspection, and visible thumbnails as needed. The file-based authoring tools and capture load the payload closure they need.

Asset, entity, and project settings edits share undo and redo across Level switches in the open project. **Save project** writes all dirty Level drafts, assets, and project settings in one transaction. Native project saves validate affected references, detect stale edits, and recover interrupted file transactions when reopened. **Find references** lists dependent assets and Levels, including placements in unsaved Level drafts. Saves reject a material slot removal while a placement in a Level or reusable composition still assigns to that slot. Saving the mesh and repaired assignments in one transaction is supported.

**Preferences → Engine Preferences** controls the cache location, disk budget, usage, enable state, and clearing. The default global budget is 4 GiB. `TAJSENGINE_DERIVED_DATA` overrides the location for the process. Within a process, simultaneous requests for the same decoded texture or derived product share the in-progress result when they use the same enabled cache and budget. Clearing derived products leaves the project's `Bulk/` intact.

## Command line

The CLI and the editor share the asset registry, property validation, and save operations. `--list-properties` lists entity and material properties with their units. `--list-assets` prints stable IDs, types, revisions, and dependencies as tab-separated data.

```powershell
TajsEngine --project Study/Study.tproject --init-project Study
TajsEngine --project Survey/Survey.tproject --init-project Survey --content-root Assets --content-root Shared --levels-root Maps
TajsEngine --project Study/Study.tproject --import-asset Chair.glb --list-assets
TajsEngine --project Study/Study.tproject --import-asset Room.gltf --managed-source
TajsEngine --project Study/Study.tproject --reimport-asset BLUEPRINT_ID
TajsEngine --project Study/Study.tproject --relink-source BLUEPRINT_ID Moved/Room.gltf
TajsEngine --project Study/Study.tproject --set-asset-property MATERIAL_ID roughness 0.45
TajsEngine --project Study/Study.tproject --set-asset-property MESH_ID geometry.weld_vertices true
TajsEngine --project Study/Study.tproject --find-references ASSET_ID
TajsEngine --project Study/Study.tproject --place-asset BLUEPRINT_ID --open Study/Content/Levels/Main.tlevel --save-level Study/Content/Levels/Main.tlevel
```

For a native project from the earlier layout, move `Levels/` into `Content/` and rename `.tajs-bulk/` to `Bulk/`. Level and asset references continue to resolve by ID. Keep any original sources at their recorded paths if you plan to reimport them.

## Render settings

Open **Preferences → Project settings** to edit project defaults, create or rename quality profiles, and select the active profile. **Apply** updates the project draft as one undoable edit. Use **Save project** to persist it. Project settings and pending Level or asset edits can be saved together.

New Levels inherit rendering values. An explicit Level override takes precedence over the active quality profile, followed by project defaults and engine defaults. The Level settings panel names each value's source. **Override** keeps the current value at Level scope. **Reset** removes the override so the value follows the inherited settings again. **Reset render overrides** clears all of the Level's render overrides. The Lab's explicit fixture settings preserve repeatable comparisons.

Viewport preview choices and capture switches are session values. Use `TajsEngine --open Study/Study.tproject --list-render-settings` to inspect effective authored values and their scopes. The CLI and editor use the same setting keys, value validation, and reset behavior.

`TajsEngine --list-setting-schema` lists the known render, Editor Preference, and Engine Preference keys, with types, defaults, units, constraints, allowed scopes, and restart requirements. Personal editor settings stay in `settings.ini`. Engine cache preferences stay in `engine-preferences.json`, and the cache directory can be overridden for a process with `TAJSENGINE_DERIVED_DATA`. Platform and build scopes are available for settings owned by future target consumers.

```powershell
TajsEngine --project Study/Study.tproject --set-render-setting ao_radius_m "50 cm"
TajsEngine --open Study/Content/Levels/Main.tlevel --set-render-setting exposure_ev 1 --save-level Study/Content/Levels/Main.tlevel
TajsEngine --open Study/Content/Levels/Main.tlevel --reset-render-setting exposure_ev --save-level Study/Content/Levels/Main.tlevel
```
