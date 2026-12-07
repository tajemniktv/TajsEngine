# TajsECS migration validation

Validated on 8 December 2026 against the pre-migration `52e83f9` baseline.
The native host is Windows x64 with an AMD Ryzen 7 5800X. The engine uses the
development preset: clang-cl 22.1.3, optimized code with assertions, and the Zen 3
target. The portable core was also exercised with GCC 14 on Linux.

## Functional gates

| Gate | Result |
| --- | --- |
| Pre-migration development build and CTest | 30/30 passed |
| Migrated development build and CTest | 33/33 passed, including the three new ECS suites |
| Standalone `TAJS_ECS_ONLY` Debug configure/build/test | Passed without configuring the engine or shader toolchain |
| Core AddressSanitizer and UndefinedBehaviorSanitizer tests | Passed, including 25,000 randomized reference-model operations and exception/reentrancy cases |
| Native hierarchy workflow | Root/child creation, selection, undo/redo, save/reopen, and no incidental asset creation passed |
| Native Composition workflow | Source edits, local overrides, source propagation, revert, detach, pending edits, and docked/detached views passed |
| Native material workflow | Pending edits, document-specific saves, close/cancel/discard, cross-window undo, and Save All passed |
| clang-format 22.1.3 | 56 affected C++ files pass the repository format check |
| Clang-Tidy 22.1.3 | 37 affected translation units completed without errors; final core/domain/publication changes received a focused follow-up |

The sanitizer run disabled LeakSanitizer because the sandbox environment does not
support its ptrace requirements. The static-analysis result is not a zero-warning
claim. Remaining advisory diagnostics include deliberate moved-from/copy-failure
contract tests and style suggestions. Throwing world moves/swaps explicitly use
`noexcept(false)`; repeated query callbacks document their borrowed lvalue use.

The ECS suites cover stale and foreign handles, slot reuse, independent change
cursors, removed components, query mutation guards, failed patches and copies,
deferred command lifetimes, guarded copy-constructor reentrancy, scene identity,
affine hierarchy edits, transform-cache behavior, persistence, deterministic
renderer ordering, and retained render-resource lifetimes.

## Authoring follow-up

The subsequent authoring pass builds on the migrated world and adds recursive
entity duplication, scoped Ctrl+D/F2/Delete, selection reveal, a shared component
picker, and clearer linked-entity actions. The native development suite now passes
**34/34 tests**, including `scene.entity_duplication`.

Four isolated Windows editor workflows pass: `entity_authoring.py`,
`composition_authoring.py`, `hierarchy_creation.py`, and `material_pending_save.py`.
The new entity workflow verifies keyboard duplication as one Undo step, Redo with
the same identities, F2 selecting the full name, a pending rename committed by Add
component, selecting a newly attached component, reversible component removal, and
save/reopen. It also verifies that deleting a parent promotes children while
preserving world placement. No incidental assets are created.

The fixture contains enough rows to force virtualized scrolling. Semantic bounds
confirm that the duplicated row is visible, and creation reveals a row through an
excluding search and collapsed root. A matching search survives ordinary property
editing. An open-menu regression verifies that focused background rows cannot
duplicate, rename, or delete. The native workspace also consumes otherwise
unhandled popup input before it reaches the viewport's keyboard fallback.

The Composition workflow additionally checks disabled inherited hierarchy
actions, enabled Edit source/Detach, and Revert availability for overridden and
unmodified members. The domain duplication suite covers affine transforms, shared
resources, linked source propagation, independent overrides, failure rollback,
and allocator high-water marks after history branching.

Native window captures were visually reviewed for the default dock widths,
component action placement, hierarchy menu, and footer labels. The follow-up's 14
affected C++ files pass clang-format 22.1.3; its nine changed translation units
complete Clang-Tidy without errors. Advisory diagnostics remain, as described
above. The UI-script key operation exercises the retained widget input route;
it does not synthesize operating-system key events.

## Rendering and project preservation

The pre-migration capture hashes were recorded before changing the engine. All
**448 freshly regenerated Lab PNG captures** match those hashes byte for byte.
The capture-report images also match. This compares the same saved project data
and WARP capture workload; it does not establish performance parity on every GPU.

All 108 tracked project files retain their exact pre-migration bytes. Existing
uncommitted Lab changes and untracked assets were kept outside the migration.
The native graph schema remains compatible with versions 2 and 3.

## Native core benchmark

Commands, run after compilation and other test jobs finished:

```powershell
.\cmake-build-clang-development\tests\tajs_ecs_benchmark.exe 100000 20
.\cmake-build-clang-development\tests\tajs_ecs_benchmark.exe 1000000 20
```

Every entity has a small Transform value; one in ten has Velocity and one in four
has Mesh. The joined query therefore visits 10,000 or 100,000 matching entities.
Query and patch times below are averages over 20 iterations in one native run.
Creation, clone, and destruction are single timed batches. Reservation occurs
before the creation measurement. Checksums verify matching results between the
changed-row query and its reference scan.

| Operation | 100,000 entities | 1,000,000 entities |
| --- | ---: | ---: |
| Reserved entity/component creation | 7.101 ms | 89.709 ms |
| Joined Transform + Velocity query | 0.034 ms | 0.276 ms |
| Patch 1% of Transform values | 0.034 ms | 0.300 ms |
| Query changed Transform rows after 1% edits | 0.073 ms | 0.545 ms |
| Patch every Transform value | 3.176 ms | 28.669 ms |
| Query changed Transform rows after 100% edits | 0.088 ms | 1.202 ms |
| Clone the complete world | 1.423 ms | 20.261 ms |
| Destroy one third of the entities | 0.615 ms | 10.354 ms |

The benchmark exposed repeated type-map lookups in tracked writes. Reusing the
resolved typed pool reduced the one-million-entity full-patch measurement from
73.079 ms to 28.669 ms on this native workload. The patch guard now also covers
draft copying, preventing a custom copy constructor from invalidating that pool.

These are synthetic storage/API measurements, not engine frame times or a
comparison with Synapse. Changed-row queries still scan the participating pool
when it changes. Complete world copies remain linear work. The [TajsECS guide](tajs-ecs.md)
describes these costs and the boundaries of the implementation.
