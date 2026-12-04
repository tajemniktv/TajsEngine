# TajsEngine repository guidance

- Follow the [source layout and boundaries](docs/architecture.md) when adding files. Put implementation in the owning subsystem. Remove a folder's `.gitkeep` when it gets its first real file.
- Keep the engine independent of the viewer and editor. Route windowing and native input through `engine/platform/` and GPU operations through `engine/graphics/`. Put pass and technique decisions in `engine/renderer/`.
- Reuse the CMake preset build directories. Follow the build commands in [README.md](README.md) and verify the affected behavior before committing.
- Use `docs/` for project documentation.
