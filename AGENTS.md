# TajsEngine repository guidance

- Follow the [source layout and boundaries](docs/architecture.md) when adding files. Put implementation in the owning subsystem. Remove a folder's `.gitkeep` when it gets its first real file.
- Keep the engine independent of the viewer and editor. Route windowing and native input through `engine/platform/` and GPU operations through `engine/graphics/`. Put pass and technique decisions in `engine/renderer/`.
- Treat TajsGodot as a reference checkout. When porting an algorithm, shader, or fixture, verify the original source, retain applicable notices, and adapt its engine interfaces to TajsEngine.
- Reuse the CMake preset build directories. Follow the build commands in [README.md](README.md) and verify the affected behavior before committing.
- Store temporary artifacts in `.codex/temp/` and agent-only notes in `.codex/docs/`. Use `docs/` for project documentation.
- Preserve unrelated changes and commit significant, verified changes using Conventional Commits.
