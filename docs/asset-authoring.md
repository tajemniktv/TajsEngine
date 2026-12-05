# Asset and level authoring

The Content Browser opens asset inspectors in the same Details dock used for entities. Import a glTF or GLB to create Static Mesh assets, Materials, Texture assets, and a Blueprint for the source hierarchy. Place an editable copy of a Blueprint or reusable Scene to add its hierarchy. Place a Static Mesh directly to add its geometry. The Lab's `native-textured` level places two entities that share one mesh and material.

Assets have persistent 128-bit IDs. Names and folders organize the library. Moving or renaming a `.tasset` within the project's Content directory preserves references. Import records the source locator and subobject key for manual reimport. Unique glTF names provide subobject keys, with source indices as the fallback for unnamed or duplicate entries. Reimport refreshes geometry, textures, and the imported Blueprint while preserving independently authored materials and existing mesh slot assignments where their names still match. Native levels open and render after the source is removed.

## Ownership and inheritance

| Data | Owner |
| --- | --- |
| Geometry, topology, UVs, and named material slots | Static Mesh |
| PBR parameters, texture references, and binding samplers | Material |
| Parent reference and sparse overrides | Material Instance |
| Encoded pixels, color space, compression, and mip policy | Texture 2D |
| Linear HDR source | Environment Texture |
| Reusable authored hierarchy | Blueprint or Scene |
| Placed entities, hierarchy, components, and world settings | Level |

A Static Mesh Component references a Static Mesh asset by ID. Each named slot can inherit the mesh default or point to a different Material or Material Instance. A Material Instance resolves its parent before applying its overrides. An explicit zero or disabled value overrides inheritance, and a texture can be explicitly cleared. The renderer shares geometry and texture allocations and retains stable entity IDs for picking.

Create or update a Blueprint or Scene from a selected hierarchy. A Blueprint is a reusable object definition. A Scene is a reusable spatial composition. Both use the same entity graph. Editable-copy placement remaps entity IDs and parent links while retaining mesh and material references. Definition edits are available to future placements.

Entities can carry mesh renderer, light, camera, environment, collider, and script components. Camera, directional light, and environment components can be selected as the scene defaults. Collider dimensions use meters. Collider and script components persist authored data and references for future physics and gameplay runtimes. Skeletal meshes, animation, terrain, particle systems, audio, and node-based material authoring are future capabilities.

## Persistence and derived data

The `.tproject` descriptor identifies the project and its startup Level by ID. The `Content/` tree holds `.tasset` documents and `Levels/` holds `.tlevel` documents. These are versioned UTF-8 JSON. Large mesh and image payloads live in the project-owned `.tajs-bulk/` directory, addressed by content hash. Back up the descriptor and all three directories together. Asset and Level metadata can be indexed with the bulk directory offline. The editor loads payloads for placed content, asset inspection, and visible thumbnails as needed. The file-based authoring tools and capture load the payload closure they need.

Asset and entity edits participate in editor undo and redo. Native project saves validate affected references, detect stale edits, and recover interrupted file transactions when reopened. Deletion checks asset dependencies and saved Levels. Bundled Lab content can be saved to a writable project. **Preferences → Engine Preferences** controls the cache location, disk budget, usage, enable state, and clearing. The default global budget is 4 GiB. `TAJSENGINE_DERIVED_DATA` overrides the location for the process. Clearing derived products leaves `.tajs-bulk/` intact.

## Command line

The CLI and the editor use the same registry and material property validation. `--list-properties` lists the shared material property names and units. `--list-assets` prints stable IDs, types, revisions, and dependencies as tab-separated data.

```powershell
TajsEngine --project Study/Study.tproject --init-project Study
TajsEngine --project Study/Study.tproject --import-asset Chair.glb --list-assets
TajsEngine --project Study/Study.tproject --set-asset-property MATERIAL_ID roughness 0.45
TajsEngine --project Study/Study.tproject --place-asset BLUEPRINT_ID --scene Study/Levels/Main.tlevel --save-scene Study/Levels/Main.tlevel
```

Use `--migrate-project Old.tajsproject --project Study/Study.tproject` to convert an experimental project into an empty project directory. The converter preserves existing native asset IDs. A source-backed legacy placement must be imported to native assets before it can be written in a native level.

## Render settings

Project descriptors can define sparse `render_defaults` and named `quality_profiles`. Select a profile with `quality_profile`. An explicit setting in a Level's `settings.render` takes precedence over the selected profile, followed by the project defaults and engine defaults. A Level reset clears its render overrides. Viewport preview choices and capture switches apply for the current host session. Use `TajsEngine --scene Study/Study.tproject --list-render-settings` to inspect effective authored values and their scopes.
