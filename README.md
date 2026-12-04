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
| 1, 2, or 7 | Switch between hard shadows, 5×5 percentage-closer filtering, or contact-hardening shadows |
| 3, 4, 5, or 6 | Preview the shadow map, light visibility mask, final lighting, or ambient occlusion |
| AO on/off | Include or exclude ambient occlusion in final lighting |
| F12 | Save the selected preview as a PNG |

The viewport header shows GPU time for the frame passes or the selected intermediate pass. For repeatable captures, run the offscreen mode. It renders the four pass outputs for each technique at the default camera for each bundled scene. Add `--timings` to print each pass's GPU time.

```powershell
.\cmake-build-debug\TajsEngine.exe --capture-dir .codex\temp\captures
ctest --test-dir cmake-build-debug --output-on-failure
```

Use `--scene FILE` to open or capture a custom scene. `--no-ao` starts with ambient occlusion disabled in final lighting. `--warp` selects software rendering and `--validate` enables D3D12 GPU validation when Windows Graphics Tools is installed. Scenes support static boxes and columns, opaque metallic-roughness materials, and one directional light. The [.scene format and renderer notes](docs/architecture.md) describe how to add a scene or experiment.
