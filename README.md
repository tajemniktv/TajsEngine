# TajsEngine

TajsEngine is a standalone Direct3D 12 editor for real-time rendering experiments. Edit a scene in the live engine viewport, then inspect the passes that produce its image.

## Build on Windows x64

Use CMake 4.4 or newer, Ninja, the Windows SDK, MSVC with C++23 support, and `slangc` with DXIL support. The Vulkan SDK ships the shader compiler used for local builds. Put it on `PATH` or configure with `-DSLANG_COMPILER=C:/path/to/slangc.exe`. Open a Visual Studio Developer PowerShell before running these commands.

```powershell
cmake --preset debug
cmake --build --preset debug
.\cmake-build-debug\TajsEngine.exe
```

Use the `release` configure and build presets for an optimized build. CMake compiles Slang to Shader Model 6.0 DXIL and packages the shader bytecode with the editor.

```powershell
cmake --install cmake-build-release --prefix "$env:LOCALAPPDATA\Programs\TajemnikTV\TajsEngine"
```

## Edit a scene

| Input | Action |
| --- | --- |
| File → Open | Open a `.tajsproject` or `.scene`, or import glTF/GLB |
| Scene tabs and + | Switch or start a scene. Close the active tab to return to another scene, or use the scene menu to reopen it |
| File → Add object / Outliner → Set parent | Create objects, lights, and groups or reparent objects while preserving world placement |
| Content (bottom left) or Ctrl+Space | Browse project models and scenes, or select and inspect materials and textures used by the current scene |
| Output Log or Ctrl+L | Open live engine messages. Filter by severity, subsystem, or text |
| Diagnostics | Inspect completed GPU pass timings and the effective rendering provider |
| Layout / F11 | Place or hide panels, choose a preset, or enter temporary viewport focus. Panels on the same side share tabs. Drag a dock divider to resize it |
| Outliner or Ctrl+F | Search objects and use the eye control to hide or show them in the current viewport. Right-click for object actions |
| Left click, V, or G | Pick and move objects in camera-space views. Use the Outliner when inspecting the Shadow map |
| Move arrows, World / Local, or L | Drag a labeled axis or switch its coordinate space. Drag the center handle to move on the ground plane |
| F or Outliner double-click | Frame the selected object with the editor camera |
| Details | Edit transforms, materials, and lights. Press Enter or leave a field to apply it |
| Surface, Optics, Textures | Edit the selected object's material in the Details inspector |
| Ctrl+S, Ctrl+Shift+S | Save or save a copy. Bundled scenes prompt for a destination |
| Ctrl+Z, Ctrl+Y | Undo or redo changes. A drag counts as one edit |
| Right mouse drag, WASD, Q/E | Look, fly, and descend or ascend. Hold Shift to move faster |
| Set scene camera | Use the current view as the default camera for the scene and offscreen captures |
| F5, Home, End | Bookmark the current camera for this session, return to it, or reset to the saved scene view |
| Scene Settings | Tune the active scene’s lighting, display, geometry, camera, and reference settings |
| Editor or Ctrl+, | Open editor preferences for viewport pacing, fly speed, GPU timings, and distance units |
| View mode or F7 | Browse the Scene, Lighting, Geometry, and Materials groups. Search by name or alias, then use the arrow keys and Enter to switch views |
| 1–9 | Switch directly to the views with a numbered shortcut. Press 1 to return to Final lighting |
| Save PNG or F12 | Save the selected output as a PNG |

The editor opens **TajsEngine Lab** by default and starts in Cornell. The project includes Courtyard, the shadow and textured glTF fixtures, and [three scenes for comparing materials](docs/materials.md#lab-scenes). File → Save Project saves the active catalog with the current scene as its startup scene. Scene settings apply live and are saved with the `.scene` file.

Panel sizes, dock positions, and editor preferences are saved in `%LOCALAPPDATA%\Programs\TajemnikTV\TajsEngine\settings.ini`. Existing preferences are migrated on first launch. Outliner visibility applies to the current editor preview and its PNG captures. Loading a scene restores its authored visibility. Hiding a parent hides its subtree.

TajsUI draws the workspace and viewport into one D3D12 swap chain. See the [editor UI contracts](docs/editor-ui.md) for editing behavior and the [TajsUI reference](docs/tajs-ui.md#editor-automation) for semantic inspection and automation with `--ui-script`.

The viewport renders continuously by default with VSync enabled. Turn off **Render viewport in real time** to draw on demand, or enter a frame limit to cap scene rendering. Menus and other UI can present using the current viewport image. A limit of 0 leaves pacing to the graphics device and VSync setting. The renderer still finishes active temporal and path-reference accumulation in on-demand mode.

The view picker explains each output. The viewport shows timings for the last completed frame and reports an effective fallback when one is needed. In Path Reference, the viewport reports progress in samples per pixel.

Editor and capture sessions write a UTF-8 log under `%LOCALAPPDATA%\Programs\TajemnikTV\TajsEngine\logs`. Logs include application, asset, scene, renderer, and D3D12 diagnostics. Use `--validate` to include debug entries.

The editor retains the latest 2,048 session messages for Output Log, including startup and debug messages. **Follow** scrolls to new entries while no row is selected. **Copy** copies the selected entry. **Clear** clears the drawer view and preserves the session log file.

For repeatable captures, run the offscreen mode. It uses the saved scene settings and camera for each shadow technique and its outputs. Add `--reflections` to composite screen-space reflections into final lighting. Add `--timings` to print each pass's GPU time.

```powershell
.\cmake-build-debug\TajsEngine.exe --capture-dir .codex\temp\captures
ctest --test-dir cmake-build-debug --output-on-failure
```

Use `--capture-report FILE` with `--capture-dir` to save a [versioned JSON report](docs/lab-benchmarks.md#capture-reports) with the effective providers, pass execution, timings, and artifact paths.

Use `--scene FILE` to open or capture a project, native scene, or glTF/GLB. The textured scene in the Lab shows two instances of one glTF mesh. Save imported scenes as `.scene` files to keep their source references and per-instance edits. Keep the referenced glTF and its resources alongside the project.

Use `--list-properties` to discover keys for file-based authoring. The entity ID is the number after `id` in a saved scene. Repeat `--set-property` and `--reset-property` to apply a batch before writing the result.

```powershell
.\cmake-build-release\TajsEngine.exe --scene .\scene.scene --set-property 42 material.roughness 0.35 --set-property 42 transform.position.x "125 cm" --save-scene .\study.scene
```

See [file-based authoring](docs/editor-ui.md#file-based-authoring) for supported keys and value formats.

Use **File → Save Project** to persist changes to the asset catalog. **Reimport** refreshes geometry and inherited material properties on matching instances in the active scene. It preserves authored instance properties. Child position fields are relative to the parent. Deleting a parent promotes its children while preserving their world placement.

### Units

Geometry, camera clip planes, light ranges, and effect distances are stored in meters. The editor accepts `mm`, `cm`, `m`, and `km`, such as `12 mm` or `1.5 km`. Unadorned distances are meters. Imported mesh scale stays dimensionless. Enable **Always show meters** in Editor Settings for a fixed unit display. Input still accepts all four suffixes. Fly speed is in meters per second.

Directional light illuminance is in lux (lx). Point and spot intensity is in candela (cd), with inverse-square falloff inside the authored range. Surface emission is linear RGB luminance in cd/m². Calibrate a Radiance environment with its luminance scale. Exposure compensation in EV changes the display mapping. Linear PFM capture records computed luminance before exposure compensation.

### Rendering and capture

Lab’s Cornell scene combines point and spot lights with matte, metallic, and emissive surfaces. Select **Path reference** to accumulate scene-linear radiance. Scene Settings controls the sample limit, bounce limit, and Radiance HDR environment. The reference covers the current opaque and cutout BRDF with analytic lights, emissive geometry, and an environment. Repeated captures on the same backend use the same sample stream. Emissive geometry and the environment are sampled through BSDF bounces, so small or bright sources may require many samples. The bounce limit truncates transport, and ray texture sampling uses mip level zero.

The **Probe diffuse** output isolates cached diffuse lighting. **Motion vectors** and **Surface IDs** show the camera surface inputs used by temporal antialiasing. The viewport shows the active output provider and reports fallbacks. [Repeatable Lab benchmarks](docs/lab-benchmarks.md) compare raster captures against the path reference and measure culling on a larger scene.

```powershell
./cmake-build-release/TajsEngine.exe --scene ./cmake-build-release/assets/lab.tajsproject --capture-dir .codex/temp/reference --path-samples 32 --size 640x360
```

The reference capture writes a display PNG and a scene-linear PFM. For raster experiments, use `--technique hard|filtered|soft|ray` and `--output` with an output file stem such as `lighting` or `visibility`. Add `--linear` to save the raster lighting as a PFM. `--no-gpu-culling` selects the direct-draw control for capture.

### Imported assets

See [Author materials](docs/materials.md) for texture channels, inheritance, and scene format options.

The importer handles static indexed or unindexed triangles, affine node placement, PNG/JPEG images, core metallic-roughness materials, and opaque or alpha-masked surfaces. The editor exposes base color, roughness, metallic, and emission previews. Material bindings support up to 16,383 typed texture views on D3D12 Binding Tier 2 and above, or 111 on Tier 1. Raster material textures use trilinear filtering and glTF wrap modes. Animated, blended, and compressed geometry or textures require additional support. `--no-ao` starts with ambient occlusion disabled in final lighting. `--warp` selects software rendering and `--validate` enables D3D12 GPU validation when Windows Graphics Tools is installed. Scenes support static boxes, columns, imported mesh instances, one directional light, and multiple point and spot lights. Software ray shadows and reference paths share reusable mesh BLASes and a refittable instance TLAS. Screen-space reflections resolve hits from the current camera image. The [.scene format and renderer notes](docs/architecture.md) describe how to add a scene or experiment.
