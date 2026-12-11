# Coding conventions

These conventions apply to first-party code. Keep changes local to the task.
When existing code differs, preserve working behavior and avoid unrelated churn.

## Formatting and names

Let the pinned formatter handle layout. [.clang-format](../.clang-format) and
[.editorconfig](../.editorconfig) define presentation. Keep braces around control
bodies, separate logical blocks and avoid hand alignment. Preserve include order
and macro semantics. Do not apply C++ formatting to Slang.

Use east const (`T const&`, `T const*`) and attach pointers and references to
the type (`T* p`, `T& r`). Use `const` and `constexpr` to communicate invariants.

| Entity | Examples |
| --- | --- |
| Namespace, file, directory | `tajs::renderer`, `ray_acceleration.cpp` |
| Type, enum, alias, concept, type template parameter | `StaticMesh`, `RenderMode`, `ResourceType` |
| Enum value | `PathTracing` |
| Function, parameter, local, public field, constant | `build_bvh`, `frame_index`, `max_frames_in_flight` |
| Private or protected non-static member | `frame_index_` |
| Macro | `TAJS_ASSERT` |
| Slang type, function, variable | `SurfaceMaterial`, `sample_light`, `view_index` |

Use descriptive names. Short conventional math names such as `uv`, `pdf`, `wi`
and `wo` work well in a narrow numerical context. Preserve SDK overrides, exported
symbols, serialized keys and shader entry names required by their consumers.

## Ownership and failure

- Make the owner visible in the API. For a borrowed reference or span, identify
  which operation can invalidate it. If work outlives the caller, retain its inputs
  through completion or pass a snapshot.
- Keep persistent IDs separate from transient handles and array indices. Resolve
  IDs against the owning document or world before use.
- Check proposed edits before publishing them. Preserve the previous usable state
  on failure where the operation promises rollback. When partial work makes a
  session unusable, surface that state explicitly.
- Include the failing operation and relevant path, identity or capability in a
  diagnostic. Let the host decide how to present it. Keep engine APIs usable
  without an editor window.

## Rendering and performance

Treat C++ and Slang layouts as a shared interface. Check size, offsets, alignment,
binding and units on both sides when a field changes. Keep layout assertions near
the declarations and compile affected shader variants. Preserve GPU references
until the submission that consumes them retires.

Use names that distinguish world, view and screen coordinates, linear and display
color, and bytes and element counts when ambiguity could change the result.
Explain numerical assumptions at the calculation that relies on them.

Measure performance changes with a repeatable workload. Check output correctness
alongside timings. Separate initialization and shader preparation from steady-state
cost when the distinction matters.

## Native tests

Put cases under `tests/native/<subsystem>/` with the owning subsystem. Register
through the embedded GoogleTest suite and use CTest labels and timeouts for selection.
Keep test-only shaders and inputs under `tests/`.

- Assert observable invariants. For a regression, exercise the sequence that broke.
  Explain tolerances next to numerical comparisons.
- Use GoogleTest assertions or the [shared fatal assertion](../tests/support/assertions.h)
  for helper and worker-thread invariants. Seed randomized checks explicitly and
  include the seed in failure context.
- Use a fixture-owned temporary directory for writable projects. Keep cases
  independent of execution order and the developer's local Lab.
- Own GPU setup in the fixture and preserve the CTest graphics lock.
  Use `GTEST_SKIP()` with the missing capability when the required path cannot run.

## Inspections

Verify diagnostics against the code. Check ownership, exception safety, ABI,
GPU layout and hot paths before applying suggestions. Avoid blanket semantic fixes
and changes to vendored or generated files to reduce warning counts.

When a warning is intentional, use the narrowest applicable suppression with
the check name and reason. See [Development](DEVELOPMENT.md#check-a-change)
for scoped formatting and analysis.
