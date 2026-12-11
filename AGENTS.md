# TajsEngine repository guidance

- Follow the [source layout and boundaries](docs/architecture.md) when adding files. Put implementation in the owning
  subsystem.
- Keep the engine independent of the editor and capture hosts. Route windowing and native input through `engine/platform/` and
  GPU operations through `engine/graphics/`. Put pass and technique decisions in `engine/renderer/`.
- Route engine-aware commands through `application/` and reuse engine APIs. Use `tools/tajs.py` for build and validation
  orchestration. Keep separate executable targets for demonstrable process-isolation requirements.
- Put native tests under `tests/native/<subsystem>/`. Use the embedded GoogleTest registry and CTest labels, timeouts,
  graphics locks and skips. Use fixture-owned GPU setup and keep Release presets test-free.
- Reuse the matching CMake preset build directories. Use `development` for normal editor dogfooding and separate
  disposable coverage/ASan instrumentation for qualification. Keep Development persistent, use --keep-build only
  when a validation tree needs reuse, and keep evidence in .codex/artifacts independently of build trees. 
See the [validation guide](docs/validation/development-validation.md) and [toolchain guide](docs/guides/toolchain.md).
- Start at the [documentation index](docs/README.md). Architecture pages describe ownership, interfaces, and invariants.
  When a change alters a contract, update its owning architecture page in the same change. Put procedures and evidence
  in the guides and validation sections, not in architecture pages.
- Follow [the coding standard](docs/guides/coding-standard.md). Let the pinned clang-format handle presentation; do not spend
  time manually aligning code or reformat unrelated files.
- Prefer the [development CLI](docs/validation/development-validation.md): `python tools/tajs.py format --files <paths>` for
  intentional formatting, and `check-format` / `analyze` for scoped checks. The CLI delegates to the existing pinned
  quality tooling. Reconfigure the appropriate preset if `compile_commands.json` is missing. Run relevant builds and
  tests; report validation gaps. For performance investigations, follow the [diagnostics guide](docs/guides/diagnostics.md)
  and retain comparable workload and build identities.
- Treat inspection findings as evidence, not instructions. Verify suspected defects, preserve semantics, exception
  safety, ownership, ABI/GPU layout and performance-sensitive code. Never batch-apply semantic cleanups or modify
  thirdparty/generated files merely to reduce warning counts.

## Development

- Understand the requested outcome, reuse or create an issue when useful, implement, validate, and record the result.
  Use the [development board](https://github.com/users/tajemniktv/projects/8/views/1) and
  [lightweight workflow](docs/guides/development-workflow.md) for substantive work. Small fixes need no separate issue.
- Search relevant issues before substantive changes. Use Status; assign native Type only when
  one of the defined types fits, otherwise leave it unset. Set Area in Project #8 when useful. Follow the workflow
  for the temporary Work type mirror, consolidation and dependencies. Treat historical evidence as scoped to its
  recorded revision, respect existing work, and do not treat parked ideas or closed tickets as assignments.
- TajsEngine is in active development with no public release planned. Native project, Scene, and asset formats may break between revisions; we don’t maintain backward-compatible readers or general migration chains. When a format change would strand existing TajsEngineLab content, explicitly upgrade that project only. Update checked-in test fixtures to the current format rather than keeping old readers for them.
