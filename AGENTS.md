# TajsEngine repository guidance

- Follow the [source layout and boundaries](docs/architecture.md) when adding files. Put implementation in the owning
  subsystem.
- Keep the engine independent of the viewer and editor. Route windowing and native input through `engine/platform/` and
  GPU operations through `engine/graphics/`. Put pass and technique decisions in `engine/renderer/`.
- Route engine-aware commands through `application/` and reuse engine APIs. Use `tools/tajs.py` for build and validation
  orchestration. Keep separate executable targets for demonstrable process-isolation requirements.
- Put native tests under `tests/native/<subsystem>/`. Use the embedded GoogleTest registry and CTest labels, timeouts,
  graphics locks and skips. Use fixture-owned GPU setup and keep Release presets test-free.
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

## Development

- Understand the requested outcome, reuse or create an issue when useful, implement, validate, and record the result.
  Use the [development board](https://github.com/users/tajemniktv/projects/8/views/1) and
  [lightweight workflow](docs/development-workflow.md) for substantive work. Small fixes need no separate issue.
- Search relevant issues before substantive changes. Use native Type, Priority and Status; set Area in Project #8
  when useful. Treat historical evidence as scoped to its recorded revision. Respect existing work and dependencies,
  report validation gaps, and do not treat parked ideas or closed tickets as assignments.
