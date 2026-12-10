# Asset and level authoring

Select an asset in the Content Browser, then double-click or press Enter to open its dedicated editor in the document tab strip. A single Content Browser selection leaves the active document and Details unchanged. An asset view can detach into a separate window and dock back into the workspace. Both hosts edit the same project draft. Import a supported model source to create native meshes, Materials, Texture assets, animation data where supported, and a Composition for the source hierarchy. Place a Composition to add a linked instance of its hierarchy. Place a Static Mesh directly to add its geometry. The Lab's Native Textured Level places two entities that share one mesh and material.

Assets have persistent 128-bit IDs. Names and folders organize the library. Moving or renaming a `.tasset` among the project's content roots preserves references. Native Levels open and render after an import source is removed.

The Content Browser can rename or move a folder containing native assets, Levels, and ordinary files. Save pending asset and Level edits before moving such a folder. Native IDs and startup Level selection follow the folder, and asset destinations must remain inside a content root. Duplicate or delete native documents through their own commands. If moving a folder also moves an external import source, use **Relink source** to update its optional reimport path.

## Source import and reimport

An import records its source path, subobject key, importer version and options, import group, and SHA-256 fingerprint of the source file closure and recovery policy. Standalone imports can reimport from the external source. **Import with managed source** copies the model or image into the project's `Sources/Imports/` store. This includes glTF buffers/images, OBJ material libraries and their images, or FBX external images, with their relative layout preserved. FBX embedded images remain inside the copied FBX. Managed source snapshots are separate from native bulk and derived data. Source decoding and validation finish before the native catalog changes; a dependency changing during a new managed copy rejects that staged import.

Content Browser imports and source-file drops create new native assets in the selected folder. Importing without a destination uses the project's default asset folders. Reimport preserves the file locations of existing assets. New source objects join the existing folder when the whole import group shares one.

TajsEngine supports paths longer than `MAX_PATH` when Windows has the **Enable Win32 long paths** policy enabled. [Windows long-path requirements](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation)

Use **Reimport** from an imported asset's menu to refresh its import group. Use **Relink source** to select a replacement locator for the same group and model format. Matching mesh, material, and texture assets keep their asset IDs, authored material edits, mesh settings, and slot assignments. Unique source mesh/material names provide stable subobject keys. Reordered material sections follow those keys and retain native slot IDs. FBX objects with repeated or missing names use the file's original object IDs; an exporter recreating those objects can change their source identity. FBX instances with identical material bindings share one native mesh; distinct binding variants use source-node identities. When changed input leaves only an index match, the engine retains the existing asset and reports the ambiguity in the Output Log. Missing source objects are also reported and retained. The CLI accepts `--allow-index-matches` when you have verified those associations. Renaming a native asset changes its catalog name, independently of its source path and source-object key.

Geometry and image reimports preserve Composition entity IDs and linked instance overrides when the imported hierarchy is unchanged. Any change to the imported hierarchy, including node order, names, transforms, or mesh assignments, offers **Preserve**, **Replace**, and **Cancel**. **Preserve** keeps the current native hierarchy and its instance overrides while allowing mesh and image assets to refresh. **Replace** gives the incoming hierarchy fresh entity IDs; linked instances follow the replacement, and overrides targeting old members remain dormant instead of being applied to a different imported node. The CLI preserves the hierarchy by default and accepts `--replace-imported-hierarchy` when replacement is intended. Saving the refreshed asset catalog publishes the new provenance alongside the native payloads.

Imported nodes currently have no persistent source-node key. Display names and source array indices cannot establish their identity safely across hierarchy replacement. Preserving individual imported node identities through structural reimport requires a future source-node mapping. Ordinary edits inside the native Composition editor already preserve entity IDs and propagate to linked instances as described below.

### Supported source formats

| Source | Imported data and limits |
| --- | --- |
| glTF / GLB | Geometry/topology, hierarchy, clips, skins, morphs, material variants, compressed buffers/textures, cameras/lights and supported material extensions. `BLEND` retains opacity blending independently of physical transmission; `MASK` retains its alpha cutoff. |
| OBJ + MTL | Polygon objects/groups, concave polygon triangulation, explicit or smoothing-group normals, UVs, named material sections, and relative MTL/image dependencies. Source coordinates are interpreted as right-handed Y-up meters. Rational curves/surfaces and vertex-color extensions are rejected. |
| FBX | Polygon meshes, clips, skinning, morphs, shared instances, hierarchy, source units/axes, pivots, affine transforms, material sections, and external or embedded images. Recognized PBR shaders map to native properties; legacy Lambert/Phong materials are approximated with native GGX shading. |
| Blender | Installed Blender evaluates an active-frame snapshot, including supported modifiers and materials, into managed native data. Source scripts are not auto-executed. Complex node graphs and animation export remain outside this bridge. |
| PBRT v4 (including PLY mesh dependencies) | Native RGB conversion of supported PBRT scene/material constructs and ASCII/binary PLY geometry. Unsupported hair, general media and relative-IOR interfaces fail explicitly. See the detailed conversion contract. |
| PNG / JPEG | Texture 2D image data through the native image codec. |
| TGA | Uncompressed and RLE RGB(A), grayscale, and indexed images, including origin and alpha metadata. |
| DDS | One 2D surface in BC1, BC2, BC3, BC4, or BC5 UNORM, or supported uncompressed RGB(A)/R/RG layouts. Cube maps, volumes, arrays, BC6/BC7, signed, floating-point, and typeless source variants are rejected with a format diagnostic. |
| KTX2 / WebP | Supported LDR Basis ETC1S/UASTC 2D textures and WebP images. Container acceptance does not imply support for every texture layout or authored mip chain. |
| Radiance HDR / OpenEXR / PFM | Floating-point image and environment inputs, with format-specific layout validation. Heightfield import preserves floating-point elevation precision. |

OBJ and FBX texture conversions produce native images where channels need repacking. Separate roughness and metalness maps occupy the native green and blue channels; opacity can be combined with base color. MTL dissolve and legacy FBX transparency control opacity, independently of transmission. Normal maps follow the converted UV convention, and supported height maps become tangent-space normals. Two distinct UV sets/transforms per material are supported; incompatible packed-map coordinates and unsupported procedural/layered textures require baking in the source authoring tool. Conversion approximations and unsupported shading properties appear in the import diagnostics.

FBX retains supported animation stacks, skin palettes and blend-shape channels in native animation data. Unsupported source controllers, geometry caches and material behavior remain diagnosed conversion limits. An unavailable stored texture path can resolve to one unambiguous nearby file; that recovery is reported. Unrelated texture files are not guessed into material slots. [Source import contracts](../reference/asset-import-formats.md) is the detailed source of format-specific behavior and corpus-validation scope.

Model imports are strict about missing external images by default. After that specific failure, **Import without missing textures** retries with the original destination and import context. The CLI exposes the same choice through `--allow-missing-textures`. This retains geometry, material parameters, and every usable referenced image while reporting each omitted image for manual material repair. Missing geometry buffers or MTL libraries, corrupt images, and ambiguous texture paths still fail. The recovery choice is stored in import provenance and inherited by reimport.

After restoring a missing image, **Reimport** reads it from a standalone external source. A managed import reads its owned snapshot, so use **Relink source** to select the repaired external source and copy the newly available bytes. The resulting Texture asset is available for explicit assignment in the Material editor. Existing authored material bindings, including empty or deliberately cleared slots, remain unchanged; reimport does not infer which empty binding should be filled.

Texture dimensions are limited to 16384 pixels per axis. DDS source mip lengths are validated, then native texture products start from mip zero and apply the authored mip/compression settings. BC4/BC5 decoding preserves R/RG as data with missing color channels set to zero. Reconstructing normal Z happens only for a normal-map role; generic two-channel images are not implicitly interpreted as normals.

The FBX parser is the unmodified, vendored **ufbx 0.23.1** source under its MIT license. TajsEngine's staging, material, dependency, and native-asset adapter is implemented in `engine/assets/fbx.cpp`. This source dependency needs no separate SDK, runtime library, or converter. OBJ/MTL, TGA, and DDS parsing add no third-party dependency. See `thirdparty/ufbx/README.tajs.md` for provenance and the retained license.

## Ownership and inheritance

| Data | Owner |
| --- | --- |
| Geometry, topology, UVs, named material slots, and shared collision settings | Static Mesh |
| Shading model, PBR parameters, texture references, and binding samplers | Material |
| Parent reference and sparse overrides | Material Instance |
| Encoded pixels, image dimensions, color space, compression, and mip policy | Texture 2D |
| Linear HDR source | Environment Texture |
| Reusable authored hierarchy, including nested Composition instances | Composition |
| Local entities, linked instance roots and overrides, and active world selections | Level |

A Static Mesh Component references a Static Mesh asset by ID. Each named slot can inherit the mesh default or point to a different Material or Material Instance. A Material Instance resolves its parent before applying its overrides. An explicit zero or disabled value overrides inheritance, and a texture can be explicitly cleared. The renderer shares geometry and texture allocations and retains stable entity IDs for picking.

Material assets record the engine's `pbr` shading model. Texture 2D dimensions are available in the asset manifest when the asset has been saved with extent metadata. The Static Mesh editor can set exact vertex welding for the next reimport and adjust the padding in meters used for shared bounds collision. A Static Mesh Component controls whether its placement participates in collision.

Create a Composition from a selected hierarchy. A Composition can contain one entity with several components, a full fixture, or nested instances of other Compositions. Its dedicated editor uses the same Outliner, entity selection, Transform fields, and component sections in Details as a Level. The same Entity owns the transform for its components; a separately positioned light or mesh belongs on a child Entity.

### Linked Composition instances

Placing a Composition creates a source reference and a local instance root. Its resolved children appear in the Outliner and viewport without being copied into the Level's authored entity list. The source can contain a single root or several roots; several source roots appear beneath a local instance container. Meshes, materials, and textures remain shared asset references.

An instance's name, parent, position, rotation, and scale belong to its local root. Initial placement preserves a single source root's transform and adds the requested position offset; subsequent root placement remains local. Source component values and child transforms are inherited. Editing an inherited entity records sparse property overrides in the containing Level or Composition. Other source properties continue to propagate, including edits through nested Composition definitions. An explicit override remains pinned even if the source temporarily takes the same value. Translation coordinates are overridden separately; rotation and scale share the stored affine basis so shear is preserved.

Source edits immediately affect open dependent previews and remain subject to the source document's Undo and Save. They do not dirty or rewrite dependent Levels. Saving a Level includes changed Composition sources in its dependency closure, so a local override targeting a newly added source entity reopens against the same source definition. Unrelated drafts remain unsaved.

Reverting a selected inherited member removes that member's overrides; reverting the instance root removes its instance overrides. Revert preserves local root placement. Detaching an instance materializes ordinary local entities, preserves the root ID, allocates local IDs for children, and keeps shared asset references. Later source changes no longer affect those detached entities.

Use **Place linked instance** from a Composition asset. **Edit source**, **Revert overrides**, and **Detach instance** are available from linked entity Details and the Outliner context menu. Detach acts on the outer authored instance containing the selected member. An inherited camera, environment, or directional light can be selected as the Level's active component; detaching remaps that selection to the corresponding local entity.

Adding, deleting, or reparenting inherited entities requires editing their source or detaching their owning instance first. Source additions and removals propagate to linked placements; surviving members keep stable resolved IDs. Overrides for removed source members or removed components remain dormant, allowing source undo or restoration to recover the local intent. Cyclic Composition references and incompatible or missing source assets are rejected.

Older Levels containing independent copied entities remain ordinary local entities. They are not silently converted into links to a guessed source.

Entities can carry mesh, animation, light, camera, environment, collider and script components. Terrain recipes belong to Static Mesh assets and sky recipes belong to Environment Texture assets; entities reference them through ordinary Static Mesh and Environment components. Camera, directional light, and environment components can be selected as the level defaults. Imported animation supports clip playback, skinning and morphs with previous-pose motion. Native terrain supports heightfield editing and import; sky evaluates an atmospheric environment with ozone absorption and optional approximate multiple scattering. See [sky and terrain](terrain-and-sky.md). Collider dimensions use meters. Collider and script components persist authored data and references for future physics and gameplay runtimes. Particle systems, audio, terrain streaming and node-based material authoring remain future capabilities.

## Persistence and derived data

The `.tproject` descriptor identifies the project and its startup Level by ID. By default, `Content/` holds `.tasset` documents and newly created Levels go in `Content/Levels/`. The descriptor can specify multiple project-relative `content_roots` and a `levels_root` for newly saved Levels. Levels can be moved or renamed anywhere within these roots without changing their IDs. A duplicate gets a new Level ID and retains the original asset references. Deleting the startup Level requires a saved replacement. These documents are versioned UTF-8 JSON. Large mesh and image payloads live in the project-owned `Bulk/` directory, addressed by content hash. Keep the descriptor, configured content and Level directories, and `Bulk/` together when copying a project. `Sources/` is a conventional location for optional original imports. Asset and Level metadata can be indexed with the bulk directory offline. The editor loads payloads for placed content, asset inspection, and visible thumbnails as needed. The file-based authoring tools and capture load the payload closure they need.

Asset, entity, and project settings edits share project undo and redo. **Save Document** writes the focused document and the dependencies it needs for a valid saved state. **Save All** writes all dirty Level drafts, assets, and project settings in one transaction. Native project saves validate affected references, detect stale edits, and recover interrupted file transactions when reopened. **Find references** opens a results pane with dependent assets and the owning Level, entity, and field for Level references. Select a row to inspect the asset or open the Level and select the entity. Open drafts take precedence over their saved Levels. Saves reject a material slot removal while a placement in a Level or reusable composition still assigns to that slot. Saving the mesh and repaired assignments in one transaction is supported.

The **Derived Data Cache** section in **Editor Preferences** controls the cache location, disk budget, usage, enable state, and clearing. The default global budget is 4 GiB. `TAJSENGINE_DERIVED_DATA` overrides the location for the process. Within a process, simultaneous requests for the same decoded texture or derived product share the in-progress result when they use the same enabled cache and budget. Clearing derived products leaves the project's `Bulk/` intact.

## Command line

The CLI and the editor share the project authoring session, asset registry, property validation, and save operations. `--list-properties` lists entity and material properties with their units. `--list-assets` prints stable IDs, types, revisions, and dependencies as tab-separated data. `--open FILE --list-entities` prints the resolved Level hierarchy as `id`, `parent`, `name`, `components`, `origin`, `instance`, `source`, and `path` columns. The origin distinguishes local entities, linked roots, and linked members; source paths identify the nested Composition and source entity IDs. Tabs, newlines, and backslashes in names are escaped.

Use those resolved entity IDs with `--set-property` to author local overrides. `--reset-property` retains its built-in default reset meaning; `--revert-composition ENTITY` removes the selected member's overrides, or all instance overrides when the root is selected. `--detach-composition ENTITY` detaches the owning instance. Property edits, Revert, and Detach execute in command-line order and save as one validated Level transaction.

```powershell
TajsEngine --project Study/Study.tproject --init-project Study
TajsEngine --project Survey/Survey.tproject --init-project Survey --content-root Assets --content-root Shared --levels-root Maps
TajsEngine --project Study/Study.tproject --import-asset Chair.glb --list-assets
TajsEngine --project Study/Study.tproject --import-asset Chair.glb --import-destination "Content/Furniture"
TajsEngine --project Study/Study.tproject --import-asset Room.gltf --managed-source
TajsEngine --project Study/Study.tproject --import-asset Archive/Chair.fbx --managed-source --allow-missing-textures
TajsEngine --project Study/Study.tproject --reimport-asset COMPOSITION_ID
TajsEngine --project Study/Study.tproject --relink-source COMPOSITION_ID Moved/Room.gltf
TajsEngine --project Study/Study.tproject --set-asset-property MATERIAL_ID roughness 0.45
TajsEngine --project Study/Study.tproject --set-material-texture MATERIAL_ID base_color_texture TEXTURE_ID
TajsEngine --project Study/Study.tproject --clear-material-texture MATERIAL_INSTANCE_ID base_color_texture
TajsEngine --project Study/Study.tproject --reset-material-texture MATERIAL_INSTANCE_ID base_color_texture
TajsEngine --project Study/Study.tproject --set-asset-property MESH_ID geometry.weld_vertices true
TajsEngine --project Study/Study.tproject --find-references ASSET_ID
TajsEngine --project Study/Study.tproject --place-asset COMPOSITION_ID --open Study/Content/Levels/Main.tlevel --save-level Study/Content/Levels/Main.tlevel
TajsEngine --open Study/Content/Levels/Main.tlevel --list-entities
TajsEngine --open Study/Content/Levels/Main.tlevel --set-property ENTITY_ID light.intensity 250 --save-level Study/Content/Levels/Main.tlevel
TajsEngine --open Study/Content/Levels/Main.tlevel --revert-composition ENTITY_ID --save-level Study/Content/Levels/Main.tlevel
TajsEngine --open Study/Content/Levels/Main.tlevel --detach-composition INSTANCE_ID --save-level Study/Content/Levels/Independent.tlevel
```

Material texture commands use native texture-property keys such as `base_color_texture`, `normal_texture`, or `metallic_roughness_texture`. **Set** assigns an existing Texture 2D asset with UV channel 0 and repeat addressing. **Clear** stores an explicitly empty binding; **Reset** restores inheritance on a Material Instance and removes the binding on a base Material. Scalar and texture asset edits run in command-line order as one validated batch: a rejected edit leaves the saved assets unchanged.

For a native project from the earlier layout, move `Levels/` into `Content/` and rename `.tajs-bulk/` to `Bulk/`. Level and asset references continue to resolve by ID. Keep any original sources at their recorded paths if you plan to reimport them.

## Render settings

Open **File → Project Settings** to edit the project's concrete rendering choices. Valid changes take effect in the project draft and participate in Undo. Use **Save Document** for Project Settings or **Save All** for pending Level and asset edits as well.

Levels use their owning project's saved render values. A left reset icon appears when a value differs from its shipped default; **Reset** assigns that default. There are no quality profiles or inherited render-setting layers. Camera optics, Environment properties, and light settings belong to their authored components. The Lab uses its project settings and passes workload-specific sampling options to captures. See [Project render settings](../reference/project-render-settings.md) for the supported methods, categories and versioned storage contract.

Viewport output choices, including the temporary Reference override, and capture switches do not alter saved project settings. Use `TajsEngine --open Study/Study.tproject --list-render-settings` to inspect authored values, shipped defaults and whether each value differs. The CLI and editor use the same setting keys, validation and reset behavior. Schema-one project defaults and the selected profile migrate to one concrete snapshot when read; opening alone does not rewrite the file. The former Level-local `settings.render` object is not accepted: render configuration belongs to the owning project.

`TajsEngine --list-setting-schema` lists the known render, Editor Preference, and Engine Preference keys, with types, defaults, units, constraints, allowed scopes, and restart requirements. Personal editor settings stay in `settings.ini`. Engine cache preferences stay in `engine-preferences.json`, and the cache directory can be overridden for a process with `TAJSENGINE_DERIVED_DATA`. Platform and build scopes are available for settings owned by future target consumers.

```powershell
TajsEngine --project Study/Study.tproject --set-render-setting ao_radius_m "50 cm"
TajsEngine --project Study/Study.tproject --set-render-setting exposure_ev 1
TajsEngine --project Study/Study.tproject --reset-render-setting exposure_ev
```
