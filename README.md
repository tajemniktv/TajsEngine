# TajsEngine

TajsEngine is a standalone Direct3D 12 editor for real-time rendering experiments. Edit a scene in the live engine viewport, then inspect the passes that produce its image.

## Build on Windows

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
| Open | Open a saved `.scene`, start a new scene, or load the courtyard or shadow fixture |
| Left click, then V or G | Pick in Final lighting, then select or drag along the ground plane. Use the scene list to select in any pass preview |
| Inspector | Rename objects, edit positions and dimensions, set base color, roughness, and metallic, or adjust the directional light. Press Enter or leave a field to apply it |
| Ctrl+S, Ctrl+Shift+S | Save or save a copy. Bundled scenes prompt for a destination |
| Ctrl+Z, Ctrl+Y | Undo or redo changes. A drag counts as one edit |
| Right mouse drag, WASD, Q/E | Look, fly, and descend or ascend. Hold Shift to move faster |
| Set scene camera | Use the current view as the default camera for the scene and offscreen captures |
| F5, Home, End | Bookmark the current camera for this session, return to it, or reset to the saved scene view |
| Render settings or Ctrl+, | Choose the shadow technique, ambient occlusion, screen-space reflections, exposure, and GPU timing display |
| Output or 1–7 | Inspect final lighting, camera depth, surface normals, the shadow map, visibility, ambient occlusion, or reflections |
| Save PNG or F12 | Save the selected output as a PNG |

Render settings are saved per user at `%LOCALAPPDATA%\TajemnikTV\TajsEngine\settings.ini`. Restore defaults resets these preferences and leaves the scene document intact.

For repeatable captures, run the offscreen mode. It renders seven outputs for each shadow technique from the scene's default camera. Add `--reflections` to composite screen-space reflections into final lighting. Add `--timings` to print each pass's GPU time.

```powershell
.\cmake-build-debug\TajsEngine.exe --capture-dir .codex\temp\captures
ctest --test-dir cmake-build-debug --output-on-failure
```

Use `--scene FILE` to open or capture a custom scene. `--no-ao` starts with ambient occlusion disabled in final lighting. `--warp` selects software rendering and `--validate` enables D3D12 GPU validation when Windows Graphics Tools is installed. Scenes support static boxes and columns, opaque metallic-roughness materials, and one directional light. The software ray-traced shadow mode runs through D3D12 shader traversal of the scene's triangle BVH. Screen-space reflections resolve hits from the current camera image. The [.scene format and renderer notes](docs/architecture.md) describe how to add a scene or experiment.
