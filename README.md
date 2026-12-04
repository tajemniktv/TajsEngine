# TajsEngine

TajsEngine is a standalone Direct3D 12 scene viewer for real-time rendering experiments. Switch shadow techniques in a fixed view and inspect how the shadow map and visibility mask feed the final image.

## Build on Windows

Use CMake 4.4 or newer, Ninja, the Windows SDK, and MSVC with C++23 support. Open a Visual Studio Developer PowerShell before running these commands.

```powershell
cmake --preset debug
cmake --build --preset debug
.\cmake-build-debug\TajsEngine.exe
```

Use the `release` configure and build presets for an optimized build.

## Explore a frame

| Input | Action |
| --- | --- |
| Scene menu | Switch between the courtyard and the shadow fixture, or open a `.scene` file |
| Right mouse drag, WASD, Q/E | Look, fly, and descend or ascend. Hold Shift to move faster |
| F5, Home, End | Bookmark the current camera for this session, return to it, or reset to the scene camera |
| 1 or 2 | Switch between a single shadow-map comparison and 5×5 percentage-closer filtering |
| 3, 4, or 5 | Preview the shadow map, light visibility mask, or final lighting |
| F12 | Save the selected preview as a PNG |

For repeatable captures, run the offscreen mode. It renders all three outputs for each technique at the default camera for each bundled scene.

```powershell
.\cmake-build-debug\TajsEngine.exe --capture-dir .codex\temp\captures
ctest --test-dir cmake-build-debug --output-on-failure
```

Use `--scene FILE` to open or capture a custom scene. `--warp` selects software rendering and `--validate` enables D3D12 GPU validation when Windows Graphics Tools is installed. The viewer currently handles static geometry, one directional light, and diffuse materials. The [.scene format and renderer notes](docs/architecture.md) describe how to add a scene or experiment.
