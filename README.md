# TajsEngine

TajsEngine is a standalone Direct3D 12 editor for real-time rendering experiments. Edit a scene in the live engine viewport, then inspect
the passes that produce its image.

> TajsEngine is in active development with no public release planned. Native project, Scene, and asset formats may break between revisions; we don’t maintain backward-compatible readers or general migration chains. When a format change would strand existing TajsEngineLab content, explicitly upgrade that project only. Update checked-in test fixtures to the current format rather than keeping old readers for them.

---

Scenes use **TajsECS**, the engine's dependency-free C++23 entity/component storage. Levels, linked Compositions, editor previews, and
offscreen rendering share the same native world model. See the [TajsECS guide](docs/reference/tajs-ecs.md) for API examples, lifetime contracts,
extension points, and the portable core build.

The [renderer port](docs/reference/renderer-port.md) describes the native primary, lighting, transparency, and reconstruction paths and their
current limits. See [visibility and device capabilities](docs/reference/visibility-pipeline.md), [source import contracts](docs/reference/asset-import-formats.md),
[sky and terrain](docs/guides/terrain-and-sky.md), and [frame-generation presentation](docs/reference/frame-generation.md) for their implementation boundaries.
Start at the [documentation index](docs/README.md) for architecture, guides, technical reference, and validation evidence.

## Build on Windows x64

Use CMake 4.4 or newer, Ninja, the Windows SDK, and the Visual Studio C++ tools. Configure downloads verified, pinned Agility SDK, Slang,
and DXC archives into the project-local graphics cache. See the [toolchain reference](docs/guides/toolchain.md) for an offline cache setup.
Run the following commands in a Visual Studio x64 Developer PowerShell.

```powershell
cmake --preset development
cmake --build --preset development
.\cmake-build-clang-development\TajsEngine.exe
```

Choose `debug`, `development` (`RelWithDebInfo` with assertions), or `release` for clang-cl and LLD targeting Zen 3. Install the **C++ Clang
tools for Windows** Visual Studio component or put `clang-cl` and `lld-link` on `PATH`. Use `msvc-debug`, `msvc-development`, or
`msvc-release` for baseline x64 builds with MSVC. Each preset has its own Ninja build directory. CMake compiles Slang to Shader Model 6.8
DXIL and packages the bytecode and matching D3D12 runtime with the editor. Startup requires SM 6.8; `--graphics-info` reports the selected
adapter's capabilities. The toolchain reference lists profile settings, overrides, and historical measurements.

```powershell
cmake --install cmake-build-clang-release --prefix "$env:LOCALAPPDATA\Programs\TajemnikTV\TajsEngine"
```

## Edit a level

| Input                                     | Action                                                                                                                                         |
|-------------------------------------------|------------------------------------------------------------------------------------------------------------------------------------------------|
| File → Open                               | Open a `.tproject` or `.tlevel`, or import glTF, GLB, OBJ, FBX, Blender, or PBRT scenes                                                         |
| Level tabs and +                          | Switch or start a level. Close the active tab to return to another level, or use the project levels menu to reopen it                          |
| Outliner → Add / right-click blank space  | Create an entity, light, camera, or primitive directly in the Level                                                                            |
| Right-click an entity → Add child        | Create a child at its parent's origin; Set parent reparents while preserving world placement                                                   |
| Right-click an entity / Details → Add component | Attach a component and select its properties. Existing component families are disabled in the menu                                      |
| Ctrl+D / right-click → Duplicate         | Duplicate the selected entity and its authored children in place. Linked Composition copies keep their source and overrides                    |
| F2 / right-click → Rename                | Focus the entity's Name field in Details and select its text                                                                                   |
| Delete                                   | Delete the selected entity while keeping its children in place, or remove the selected component                                               |
| Content (bottom left) or Ctrl+Space       | Browse project folders, files, assets, and Levels. Open assets in dedicated document tabs                                                        |
| Output Log or Ctrl+L                      | Open live engine messages. Filter by severity, subsystem, or text                                                                              |
| Diagnostics                               | Inspect completed GPU pass timings and the effective rendering provider                                                                        |
| Dock tabs / F11                           | Drag tabs to dock or reorder panels, drag a divider to resize, or use F11 for temporary viewport focus                                         |
| Outliner or Ctrl+F                        | Search objects and use the eye control to hide or show them in the current viewport. Right-click for object actions                            |
| Left click, V, G, R, T, or U              | Pick an entity or choose Select, Move, Rotate, Scale, or Combined. Use the Outliner in Shadow map view                                        |
| Transform handles, L, or X                | Drag an axis or ring, switch world/local axes, or toggle snapping. The center handle moves in the selected XZ plane or scales uniformly        |
| F or Outliner double-click                | Frame the selected object with the editor camera                                                                                               |
| Details                                   | Edit entity transforms and components. Open a Material or Material Instance from its mesh slot to edit shading                                 |
| Ctrl+S, Ctrl+Shift+S                      | Save the focused document and required dependencies, or save a Level copy                                                                       |
| Ctrl+Z, Ctrl+Y                            | Undo or redo changes. A drag counts as one edit                                                                                                |
| Right mouse drag, WASD, Q/E               | Look, fly, and descend or ascend. Hold Shift to move faster                                                                                    |
| Camera component                          | Look through or align the selected Camera. Set the active Level camera for offscreen captures                                                  |
| F5, Home, End                             | Bookmark the current editor view, return to the bookmark, or reset to a view framed around the Level                                           |
| Settings or Ctrl+,                       | Open the settings window. Use Project for render defaults and quality profiles or Editor for preferences and cache controls   |
| View mode or F7                           | Browse the Scene, Lighting, Geometry, and Materials groups. Search by name or alias, then use the arrow keys and Enter to switch views         |
| 1–9                                       | Switch directly to the views with a numbered shortcut. Press 1 to return to Final lighting                                                     |
| Viewport camera menu or F12               | Save a snapshot with F12 or choose **Export Converged PNG** for a completed finite render. Cancel an active export from the status bar.           |

Launch TajsEngine without arguments to browse to a `.tproject`, create a project, or reopen a recent one. Use **Remove** to clear a recent
entry. Use `--open FILE` to go directly to the editor or `--editor` to start with an untitled Level. The viewport shows progress while a
new output prepares its pipelines and offers **Retry** if preparation fails.

[TajsEngine Lab](projects/Lab/README.md) is a standalone reference project in the repository. Open `projects/Lab/Lab.tproject` to start in
Cornell. The same project layout and commands apply when creating and authoring your own project. Project
rendering defaults and quality profiles are saved in `.tproject` files. Levels save authored entities, components and active component selections.

Entity shortcuts work from the Outliner or viewport. Creating, duplicating, and selecting entities reveals the selected row: the Outliner
expands its parents and scrolls to it, clearing a search or visibility filter if needed. Adding a component commits any pending Details
edit first, then selects the new component and shows its properties. A duplication is one Undo step and leaves active camera and lighting
selections unchanged.

Linked Composition members can have local property overrides. Use **Edit source** to change the shared hierarchy, or **Detach** to make an
instance independent before duplicating, deleting, or reparenting its inherited members. Those structural actions are disabled on inherited
rows. Deleting an instance removes its linked members and keeps any local children in place.

Panel sizes, dock positions, and editor preferences are saved in `%LOCALAPPDATA%\Programs\TajemnikTV\TajsEngine\settings.ini`. Existing
preferences are migrated on first launch. Outliner visibility applies to the current editor preview and its PNG captures. Loading a scene
restores its authored visibility. Hiding a parent hides its subtree.

The workspace and detached asset editors share a D3D12 device. See the [Editor documentation](docs/editor/README.md) for editing behavior and
the [TajsUI reference](docs/reference/tajs-ui.md#editor-automation) for semantic inspection and automation with `--ui-script`.

The Level viewport renders scene and camera changes immediately and continues unfinished refinement. A settled view reuses its completed
image while menus and other UI present. VSync is enabled by default. Use the Editor tab in Settings to cap each editor window's
presentation rate; a limit of 0 leaves pacing to the graphics device and VSync setting.

The viewport shows editor presentation FPS, the last completed renderer GPU time, and any effective renderer fallback separately.
Path Lighting and Path Reference stop at the authored sample limit by default. Enable **Continuous path accumulation** in Project Settings
for ongoing interactive refinement. Offscreen captures always finish their finite sample budget.

Editor and capture sessions write a UTF-8 log under `%LOCALAPPDATA%\Programs\TajemnikTV\TajsEngine\logs`. Logs include application, asset,
scene, renderer, and D3D12 diagnostics. Use `--validate` to include debug entries.

The editor retains the latest 2,048 session messages for Output Log, including startup and debug messages. **Follow** scrolls to new entries
while no row is selected. **Copy** copies the selected entry. **Clear** clears the drawer view and preserves the session log file.

For repeatable captures, run the offscreen mode. It uses the saved camera and active project rendering settings for each shadow technique and its outputs. Add
`--reflections` to composite screen-space reflections into final lighting. Add `--timings` to print each pass's GPU time.

```powershell
.\cmake-build-clang-debug\TajsEngine.exe --open .\projects\Lab\Lab.tproject --all-levels --capture-dir .codex\temp\captures
ctest --test-dir cmake-build-clang-debug --output-on-failure
```

Use `--capture-report FILE` with `--capture-dir` to save a [versioned JSON report](docs/validation/lab-benchmarks.md#capture-reports) with the
effective providers, pass execution, timings, and artifact paths.

Use `--open FILE` to open a project or native level. Captures require an explicit input. A `.tproject` selects its startup level, and
`--all-levels` captures the project's levels. Import supported model sources through the Content Browser to create native assets that work even after
moving the original source. The Lab's native textured level shows two placements of one
mesh. [Asset and level authoring](docs/guides/asset-authoring.md)

Use `--list-properties` to discover keys for file-based authoring and `--open FILE --list-entities` to inspect resolved entity IDs. Repeat
`--set-property` and `--reset-property` to apply a batch before writing the result.

```powershell
.\cmake-build-clang-release\TajsEngine.exe --open .\Study\Content\Levels\Main.tlevel --set-property 42 transform.position.x "125 cm" --save-level .\Study\Content\Levels\Main.tlevel
```

See [file-based authoring](docs/guides/editor-ui.md#file-based-authoring) for supported keys and value formats.

Use **Save All** to persist pending Level, asset, and project edits together. **Reimport** refreshes matching source assets while preserving
their IDs, authored material edits, and instance overrides. Structural hierarchy changes require an explicit Preserve or Replace choice.
Child position fields are relative to the parent.
Deleting a parent promotes its children while preserving their world placement.

### Units

Geometry, camera clip planes, light ranges, and effect distances are stored in meters. The editor accepts `mm`, `cm`, `m`, and `km`, such as
`12 mm` or `1.5 km`. Unadorned distances are meters. Imported mesh scale stays dimensionless. Enable **Always show meters** in Editor
Settings for a fixed unit display. Input still accepts all four suffixes. Fly speed is in meters per second.

Directional light illuminance is in lux (lx). Point and spot intensity is in candela (cd), with inverse-square falloff inside the authored
range. Surface emission is linear RGB luminance in cd/m². Calibrate a Radiance environment with its luminance scale. Exposure compensation
in EV changes the display mapping. Linear PFM capture records computed luminance before exposure compensation.

### Rendering and capture

Lab’s Cornell scene combines point and spotlights with matte, metallic, and emissive surfaces. Select **Path reference** to accumulate
scene-linear radiance. Project Settings controls the finite sample limit, batch size, bounce limit, and optional display denoising.
The Environment component controls its Radiance HDR texture. The independent reference traces native material layers, alpha coverage,
and transmission with analytic lights, emissive geometry, and an environment. Repeated captures on the same backend use the
same sample stream. Emissive geometry and the environment are sampled through BSDF bounces, so small or bright sources may require many
samples. The bounce limit truncates transport, and ray texture sampling uses mip level zero.

The **Probe diffuse** output isolates cached diffuse lighting. **Motion vectors** and **Surface IDs** show the camera surface inputs used by
temporal antialiasing. The viewport shows the active output provider and reports
fallbacks. [Repeatable Lab benchmarks](docs/validation/lab-benchmarks.md) compare raster captures against the path reference and measure culling on a
larger scene.

```powershell
./cmake-build-clang-release/TajsEngine.exe --open ./projects/Lab/Lab.tproject --capture-dir .codex/temp/reference --path-samples 32 --size 640x360
```

The reference capture writes a display PNG and a scene-linear PFM. For raster experiments, use `--technique hard|filtered|soft|ray` and
`--output` with an output file stem such as `lighting` or `visibility`. Add `--linear` to save the raster lighting as a PFM.
`--no-gpu-culling` selects the direct-draw control for capture.

Project Settings groups Geometry, Shadows, Global illumination, Reflections, Ambient occlusion, Path transport, Reconstruction, and
Display. Project defaults and sparse quality profiles persist in `.tproject` and participate in Undo, Save, Override, and Reset.
Geometry controls include the triangle visibility buffer and depth-pyramid occlusion culling. Reconstruction offers native TAA,
FSR temporal upscaling/antialiasing, sharpness, and presentation frame generation. Effective-provider diagnostics report unavailable
features or incompatible views. The SDK's selected provider determines the supported implementation on the actual adapter.

### Imported assets

See [Author materials](docs/guides/materials.md) for texture channels, inheritance, and scene format options.

glTF/GLB imports retain animation, skins, morph targets, material variants, primitive topology, compression, and supported source material
properties. FBX includes native clips, skins, and morphs; Blender uses an installed Blender evaluator for an active-frame snapshot. PBRT v4
has a native, explicitly bounded RGB scene converter. Texture formats include PNG/JPEG, TGA, documented DDS variants, Basis/KTX2, WebP,
Radiance HDR, OpenEXR, and PFM. Opaque, masked, and alpha-blended coverage are separate from physical transmission.
See [source import contracts](docs/reference/asset-import-formats.md) for exact format boundaries and conversion diagnostics.

Material bindings support 16,383 usable typed texture views in the extended table or 92 in the bounded Tier 1 table, in addition to one
reserved fallback view. Direct heap indexing and GPU descriptor copies are selected from the adapter's queried capabilities. Material
textures preserve authored UV sets, transforms, filtering, and wrap modes. Native sky and editable heightfield terrain assets publish
through the same Level and Composition model. Software ray shadows and reference paths share mesh BLASes and a refittable instance TLAS.
Zero-area point/line primitives use raster primary visibility; a requested full-ray reference explicitly reports this fallback.

`--no-ao` starts with ambient occlusion disabled in final lighting. `--warp` selects software rendering and `--validate` enables D3D12 GPU
validation when Windows Graphics Tools is installed. See the [architecture](docs/architecture.md) for implementation details.
