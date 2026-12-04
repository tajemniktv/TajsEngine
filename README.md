# TajsEngine

TajsEngine is a standalone C++ project for real-time 3D rendering experiments. The first goal is a scene viewer that can swap rendering techniques and inspect intermediate pass outputs. The current executable is a console starter.

## Build on Windows

Use CMake 4.4 or newer, Ninja, and a C++23 compiler. With MSVC, open a Visual Studio Developer PowerShell before running these commands.

```powershell
cmake --preset debug
cmake --build --preset debug
.\cmake-build-debug\TajsEngine.exe
```

Use the `release` configure and build presets for an optimized build.

The [architecture notes](docs/architecture.md) describe where code belongs and how to bring over useful work from TajsGodot.
