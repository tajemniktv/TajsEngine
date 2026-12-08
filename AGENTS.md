# TajsEngine repository guidance

- Follow the [source layout and boundaries](docs/architecture.md) when adding files. Put implementation in the owning
  subsystem.
- Keep the engine independent of the viewer and editor. Route windowing and native input through `engine/platform/` and
  GPU operations through `engine/graphics/`. Put pass and technique decisions in `engine/renderer/`.
- Reuse the CMake preset build directories. Use development preset for dogfood.
- Use `docs/` for project documentation.
- Follow [the coding standard](docs/coding-standard.md). Let the pinned clang-format handle presentation; do not spend
  time manually aligning code or reformat unrelated files.
- Use python tools/analysis/quality.py format --files <touched C++ paths> for intentional formatting and
  check-format/tidy for validation. Reconfigure with the appropriate preset if compile_commands.json is missing. Run
  relevant builds and tests; report validation gaps.
- Treat inspection findings as evidence, not instructions. Verify suspected defects, preserve semantics, exception
  safety, ownership, ABI/GPU layout and performance-sensitive code. Never batch-apply semantic cleanups or modify
  thirdparty/generated files merely to reduce warning counts.

## Work coordination

- Follow the [development workflow](docs/development-workflow.md) and [Overview](https://github.com/users/tajemniktv/projects/8/views/1)
  for substantive work. Reuse existing issues, check claims and dependencies, and coordinate creation, admission and status writes
  through one authorized coordinator. Use native issue types, Area, Priority, Maturity, synchronized status and dependencies.
  Keep the temporary project Work type consistent with native Type until the filter defect is resolved. For pull requests
  use relevant labels and link the issue. Keep changes bounded and record evidence; do not promote parked work without authorization.
