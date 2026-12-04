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
| Open | Open a `.tajsproject` or `.scene`, import glTF/GLB, or open a bundled sample |
| Left click, then V or G | Pick in Final lighting, then select or drag along the ground plane. Use the scene list to select in any pass preview |
| Inspector | Rename objects, edit positions and dimensions, set base color, roughness, and metallic, or adjust the directional light. Press Enter or leave a field to apply it |
| Ctrl+S, Ctrl+Shift+S | Save or save a copy. Bundled scenes prompt for a destination |
| Ctrl+Z, Ctrl+Y | Undo or redo changes. A drag counts as one edit |
| Right mouse drag, WASD, Q/E | Look, fly, and descend or ascend. Hold Shift to move faster |
| Set scene camera | Use the current view as the default camera for the scene and offscreen captures |
| F5, Home, End | Bookmark the current camera for this session, return to it, or reset to the saved scene view |
| Settings or Ctrl+, | Tune shadows, ambient occlusion, screen-space reflections, and exposure under Scene. Toggle GPU timing display under Editor |
| Output or 1–7 | Inspect final lighting, camera depth, surface normals, the shadow map, visibility, ambient occlusion, or reflections |
| Save PNG or F12 | Save the selected output as a PNG |

Scene settings apply to the live viewport, participate in undo, and are written with Ctrl+S to the `.scene` file. Editor preferences such as GPU timing display are saved per user at `%LOCALAPPDATA%\TajemnikTV\TajsEngine\settings.ini`. Restore Defaults resets the current settings scope.

For repeatable captures, run the offscreen mode. It uses the saved scene settings and camera for each shadow technique and its outputs. Add `--reflections` to composite screen-space reflections into final lighting. Add `--timings` to print each pass's GPU time.

```powershell
.\cmake-build-debug\TajsEngine.exe --capture-dir .codex\temp\captures
ctest --test-dir cmake-build-debug --output-on-failure
```

Use `--scene FILE` to open or capture a native scene or glTF/GLB. **Open > Textured sample** shows two instances of one glTF mesh. Save imported scenes as `.scene` files to keep their source references and per-instance edits. Keep the referenced glTF and its resources alongside the project.

### Units

Geometry, camera clip planes, light ranges, and effect distances are stored in meters. The editor accepts `mm`, `cm`, `m`, and `km`, such as `12 mm` or `1.5 km`. Unadorned distances are meters. Imported mesh scale stays dimensionless. Set the fly camera speed in meters per second under Editor settings.

Directional light illuminance is in lux (lx). Point and spot intensity is in candela (cd), with inverse-square falloff inside the authored range. Surface emission is linear RGB luminance in cd/m². Calibrate a Radiance environment with its luminance scale. Exposure compensation in EV changes the display mapping. Linear PFM capture records computed luminance before exposure compensation.

### Rendering and capture

Open **Cornell lighting lab** for the bundled Cornell-style project. It has authored point and spot lights, local raster and ray shadows, and matte and metallic surfaces. Scene Settings can load a Radiance `.hdr` environment, switch the AO provider, and change reference sample and bounce limits. Select **Path reference** in the viewport to accumulate a scene-linear software render. The Reflections preview can use a world-space ray fallback for screen misses. Diffuse probes can replace the ambient diffuse approximation. The **Probe diffuse** output shows their contribution. Temporal antialiasing in the Lighting viewport uses camera reprojection and depth rejection, and restarts its history after scene changes.

```powershell
./cmake-build-release/TajsEngine.exe --scene ./cmake-build-release/assets/lab.tajsproject --capture-dir .codex/temp/reference --path-samples 32 --size 640x360
```

The reference capture writes a display PNG and a scene-linear PFM. For raster experiments, use `--technique hard|filtered|soft|ray` and `--output` with an output file stem such as `lighting` or `visibility`. Add `--linear` to save the raster lighting as a PFM. `--no-gpu-culling` selects the direct-draw control for capture.

### Imported assets

The importer handles static indexed or unindexed triangles, affine node placement, PNG/JPEG images, core metallic-roughness materials, and opaque or alpha-masked surfaces. The editor exposes base color, roughness, metallic, and emission previews. Material textures use up to 111 typed texture views per scene with trilinear filtering and glTF wrap modes. Animated, blended, and compressed geometry or textures require additional support. `--no-ao` starts with ambient occlusion disabled in final lighting. `--warp` selects software rendering and `--validate` enables D3D12 GPU validation when Windows Graphics Tools is installed. Scenes support static boxes, columns, imported mesh instances, one directional light, and multiple point and spot lights. Software ray shadows and reference paths share reusable mesh BLASes and a refittable instance TLAS. Screen-space reflections resolve hits from the current camera image. The [.scene format and renderer notes](docs/architecture.md) describe how to add a scene or experiment.
