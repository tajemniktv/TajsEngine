# Asset and scene authoring

The Content drawer's Project Assets view opens the asset inspector in the same Details dock used for entities. Import a glTF to create meshes, material slot defaults, materials, textures, and a prefab for the source node hierarchy. Use Place on the prefab to add that hierarchy, or Place on a static mesh to add its geometry directly. The Lab's `native-textured` scene places two entities that share one mesh asset and one material.

Assets have persistent 128-bit IDs. Names and folders organize the library. An imported asset also records its relative source file and source subobject key. Unique glTF names provide stable subobject keys, with source indices as the fallback for unnamed or duplicate entries. Reimport refreshes geometry, textures, and the imported prefab while preserving independently authored materials and existing mesh slot assignments where their names still match. Scenes open and render from native payloads after the source file is moved. Reimport requires the external source.

## Ownership and inheritance

| Data | Owner |
| --- | --- |
| Geometry, topology, UVs, and named material slots | Static Mesh |
| PBR parameters, texture references, and binding samplers | Material |
| Parent reference and sparse overrides | Material Instance |
| Encoded pixels, color space, compression, and mip policy | Texture 2D |
| Linear HDR source | Environment Texture |
| Reusable authored hierarchy | Prefab |
| Entity identity, parent, components, and world settings | Level and scene document |

A mesh renderer references a static mesh by ID. Each named slot can inherit the mesh default or point to a different material on that entity. A material instance resolves its parent before applying its overrides. An explicit zero or disabled value overrides inheritance, and a texture can be explicitly cleared. The editor's existing per-entity material overrides apply over the resolved material. The renderer shares geometry and texture allocations and retains stable entity IDs for picking. It publishes a separate GPU representation of each visible primitive.

Create a prefab from a selected entity and its descendants, or update a prefab from a selection. Placement creates an editable hierarchy with remapped entity IDs and parent links. Mesh and material IDs remain shared across placements. Editing a prefab definition updates future placements.

Entities can carry mesh renderer, light, camera, environment, collider, and script components. Camera, directional light, and environment components can be selected as the scene defaults. Collider dimensions use meters. Collider and script components persist authored data and references for future physics and gameplay runtimes. Skeletal meshes, animation, terrain, particle systems, audio, and node-based material authoring are future capabilities.

## Persistence and derived data

A `.tajsproject` uses the version 4 project format. It can name a `.tajsassets` database. Individual asset records store IDs, types, payload schema versions, revisions, and source metadata. Dependencies follow from typed references. The database is saved atomically and independently of the scene. A standalone `.scene` can refer to the same database with a relative path. Keep the scene, project and sidecar together when moving a project. Bundled Lab data can be saved to a user project.

Asset and entity edits participate in the editor's undo and redo history. Deletion checks asset dependencies and references in the open and registered scenes. Imported PNG and JPEG pixels can use RGBA8, BC1, BC3, BC5, or BC7, with optional mip generation. Block compression needs base dimensions divisible by four. BC1 has binary alpha. BC5 is for linear normal maps. Texture decode products use a bounded, versioned cache keyed by source content and decode size. The cache is regenerable and can be redirected with `TAJSENGINE_DERIVED_DATA`.

## Command line

The CLI and the editor use the same registry and material property validation. `--list-properties` lists the shared material property names and units. `--list-assets` prints stable IDs, types, revisions, and dependencies as tab-separated data.

```powershell
TajsEngine --asset-db Library.tajsassets --import-asset Chair.glb --list-assets
TajsEngine --asset-db Library.tajsassets --set-asset-property MATERIAL_ID roughness 0.45
TajsEngine --asset-db Library.tajsassets --place-asset PREFAB_ID --scene Room.scene --save-scene Furnished.scene
```
