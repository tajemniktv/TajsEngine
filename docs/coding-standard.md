# TajsEngine coding standard

This is the authoritative human/agent policy for first-party engine, editor, test,
tool and project source. Prefer correctness, understandable invariants, small
diffs and measured performance over cosmetic perfection. Existing code is not
automatically a defect for violating a new convention.

## Toolchain and ownership

| Tool / file                             | Responsibility                                                       |
|-----------------------------------------|----------------------------------------------------------------------|
| C++23, clang-cl/MSVC, CMake, Ninja      | Build and compiler diagnostics (existing /W4 /permissive-)           |
| .clang-format                           | Deterministic C/C++ formatting, LLVM 22.1.3                          |
| .clang-format-ignore                    | Exclude vendored/generated/local files                               |
| .clang-tidy                             | Explicit semantic checks, naming and advisory refactors, LLVM 22.1.3 |
| .editorconfig                           | Cross-language whitespace and encoding                               |
| .idea/inspectionProfiles/TajsEngine.xml | One complementary CLion project inspection profile                   |
| tools/analysis/quality.py               | Scope selection, format checks and parallel standalone tidy          |
| slangc / CMake shader targets           | Authoritative Slang language, target and entry-point validation      |
| CTest, debug layer, GPU validation      | Runtime behavior and graphics API correctness                        |

Tools do not replace the build or tests. A clean static report is not proof of
correctness. Upgrade LLVM deliberately, verify the config and format diffs, and
review newly introduced analyzer checks. The runner pins 22.1.3 unless an explicit
version override is passed. Do not apply C++ clang-format to Slang source.

## Formatting and naming

Use four spaces, no tabs, attached braces, no namespace indentation, a 140-column
soft target, conventional operator spacing, at most one consecutive blank line,
and simple one-statement functions/lambdas on one line when they fit. Keep braces
around control bodies, even when only one statement is present. Separate logical
blocks with blank lines as needed. Don't collapse unrelated statements to save
tokens. Alignment of nearby declarations is allowed; assignment columns, macro
tables and arbitrary cross-block alignment are not required. Do not align by
hand: use the formatter. Keep include order, qualifiers, macro bodies, literals
and comments intact during formatting; do not auto-rearrange code.

Use east const (T const&, T const*) and left-aligned pointer/reference declarators (T* p, T& r). Prefer const/constexpr
where they encode a useful invariant, not
const on every by-value parameter merely to silence inspections.

| Entity                                              | Example                                                  |
|-----------------------------------------------------|----------------------------------------------------------|
| Namespace, file, directory                          | tajs::renderer, ray_acceleration.cpp                     |
| Type, enum, alias, concept, type template parameter | StaticMesh, RenderMode, ResourceType                     |
| Enum value                                          | PathTracing                                              |
| Function, method, parameter, local, public field    | build_bvh, frame_index                                   |
| Private/protected non-static member                 | frame_index_                                             |
| Constant / static constant                          | max_frames_in_flight                                     |
| Macro                                               | TAJS_ASSERT                                              |
| ABI-defined / SDK names                             | preserve required spelling                               |
| Slang entry points                                  | preserve CMake/compiler entry names, e.g. TraceReference |
| Slang modules/functions/variables                   | snake_case for project-authored names; types PascalCase  |

Avoid changing established exported symbols, file formats, serialized property
keys, shader entry names, or API overrides purely for naming. Follow established
names at interop boundaries. Explain intentional exceptions if the analyzer
cannot infer them. Prefer descriptive names; compact conventional math names (x, y, t, n, uv, pdf, wi, wo, N) are fine
in narrow numerical contexts.

## C++ semantics and performance

- Prefer RAII and explicit lifetimes. Use value types by default, unique ownership
  when needed, shared ownership only where justified, and pointers/references/
  spans for non-owning access. Do not wrap every observer in an owning pointer.
- Use references for required inputs and nullable pointers/optional for genuine
  absence. Document view lifetime, invalidation, thread ownership and transfer
  contracts. Use named guard clauses and early returns.
- Initialize values and resources explicitly. Prefer default member initializers
  when they describe an invariant; do not change GPU buffer initialization or
  zero-fill costs without checking the calling contract.
- Prefer enum class, override, explicit converting constructors where appropriate,
  and `[[nodiscard]]` for results callers must handle. Use noexcept only when
  correct; do not turn exceptions into termination to satisfy an inspection.
- Prefer direct algorithms, ranges and structured bindings when clearer; use auto
  when type is obvious or deliberately generic, explicit types for widths,
  units, precision, overload control and GPU layout. Prefer designated
  initializers for readable aggregates, without changing layout or lifetime.
- Use fixed-width integers for persistent/binary/GPU ABI data; use size_t for
  container sizes where appropriate. Validate narrowing, signedness, shifts,
  offsets, multiplication, overflow and external input before conversion.
- Prefer checked API result handling and accurate error propagation; explicit
  discard is appropriate for genuinely optional results. Preserve exception
  cleanup, transaction rollback and debug validation. Do not remove catches,
  guards or dead-looking code based on static analysis alone.
- Use standard library or native APIs where they improve reliability. Intentional
  raw buffers, pointer arithmetic, SIMD, casts, allocators, bit packing and
  public POD/aggregate data are legitimate engine tools. Validate alignment,
  bounds, ownership, aliasing and actual allocation behavior. Do not blindly
  replace value parameters with references or change copy/move behavior.
- Use static_assert for CPU/GPU layout contracts (size, alignment, offsets and
  standard-layout/trivial-copyability where required), and assert invariants at
  appropriate boundaries. Keep binary formats, ABI and shader reflection in sync.
- Preserve precision and units, especially renderer transforms, radiometry,
  color spaces, geometry and ray traversal. Do not substitute unsafe fast math,
  change floating-point association or remove numerical guards just to simplify.
- Keep allocations, synchronization and unnecessary copies out of frame-critical
  paths when justified by profiling; measure performance rather than guessing.
- Respect subsystem boundaries in architecture.md. Do not move responsibilities,
  invent interfaces or split a module just to satisfy a complexity threshold.
- Comment rationale, invariants and unusual constraints, not syntax. Keep code
  and docs accurate; do not add repetitive comments to inflate apparent quality.

## Inspection and cleanup policy

One CLion project profile: TajsEngine. Errors are compiler/definite violations;
warnings are plausible defects or significant engineering issues; weak warnings
and hints are reviewable suggestions. Clang-Tidy has one ordinary diagnostic
severity for most checks, so do not treat all of its warnings as build blockers
by default. The checks are a curated initial allowlist, not an industry-wide
compliance claim. CLion and LLVM can overlap on genuine safety findings; no
blanket MISRA, identifier-length, magic-number, no-raw-pointer, no-heap,
single-exit or mandatory-modernization rule.

Automate **formatting**, not blanket semantic fixes. Inspect diagnostics in
context, understand the original intent, and use a narrowly scoped suppression (e.g. NOLINT with the exact check and
reason) for a confirmed intentional
exception. Keep normal compiler warnings, resource lifetime, UB and GPU layout
checks visible. Fix real defects and run relevant tests. A finding is evidence
of a possible issue, not a mandate to rewrite functioning code.

Do not automatically optimize includes, rename symbols, rearrange declarations,
run IDE code cleanup, or pass -fix/-fix-errors to clang-tidy over the repository.
Selective fixes require code review. Do not modify thirdparty or generated
artifacts. For initial migration, use a dedicated formatting-only commit after
reviewing the diff; do semantic fixes separately. Do not combine it with feature
work. No full-format migration is performed by installing this configuration.

## CLion setup

1. Settings > Editor > Code Style > C/C++ > General: select Clang-Format, not
   the CLion formatter or its compatibility mode. Select the external
   clang-format.exe matching the pinned version. The current Windows install is
   C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\Llvm\x64\bin\clang-format.exe.
2. Settings > Editor > Inspections: select the project profile TajsEngine (the XML is in .idea/inspectionProfiles/). If
   the running IDE has not picked
   it up, reopen the project or import it as a project profile. Keep the old
   Project Default profile inactive; remove it locally if no longer needed.
3. C/C++ > Static Analysis Tools > Clang-Tidy: prefer .clang-tidy files over IDE
   settings, and use external clang-tidy 22.1.3 if offered. The exact check list
   resides in the repository. CLion naming and overlapping formatting checks
   are deliberately disabled in the profile. Do not set contradictory IDE rules.
4. Set Actions on Save to reformat changed files/changed lines if desired, but
   turn off automatic code cleanup, rearrangement and optimize imports/includes.
   Commit checks may analyze changed files; Git/Codex CLI commits do not use them.
5. Inspect first-party project source (engine, editor, tests, tools and owned
   project code); exclude thirdparty, build outputs and local scratch directories.
   Slang naming is documented but not enforced by CLion's default naming preset:
   it disagrees with existing snake_case identifiers and required entry points.
   Slang compiler diagnostics remain enabled. Keep Slang indentation, braces and
   naming consistent manually or use a verified Slang-aware formatter later.

## CLI / agent workflow

Use the Visual Studio x64 Developer PowerShell with clang-format, clang-tidy,
cmake, ninja, slangc and Python (3.10+) available. From the repository root:

    cmake --preset debug
    python tools/analysis/quality.py format
    python tools/analysis/quality.py check-format
    python tools/analysis/quality.py tidy
    cmake --build --preset debug
    ctest --test-dir cmake-build-clang-debug --output-on-failure

CMake presets enable compilation-database generation. Reconfigure after changes
to build inputs, flags or SDK/toolchain. Only the explicit format command writes
C++ source; check-format, tidy and check are nonmutating to source. No automatic
semantic fixes are enabled. Tidy writes per-TU logs and summary.json under
.codex/temp/analysis (ignored by Git).

By default, scope is modified, staged and untracked first-party files relative
to HEAD. Use --base <revision> to cover a committed change range (and local
changes), --files <paths...> for explicit scope, or --full for a complete audit.
Header, CMake or .clang-tidy changes conservatively cause analysis of all
compiled first-party translation units because dependent files may be affected.
This is safe but not a dependency-graph incremental analyzer. Only compiled C/C++
files in the chosen compilation database are analyzed. Use an alternate
--build-dir for another configured preset. Choose --jobs to control parallelism.

    python tools/analysis/quality.py check --files engine/core/log.cpp
    python tools/analysis/quality.py tidy --base HEAD~1
    python tools/analysis/quality.py check-format --full
    python tools/analysis/quality.py tidy --full --jobs 4

Use --verbose to show successful-file diagnostics in the console; logs always
contain raw output. Missing selected TUs and compiler errors fail the run.
Ordinary analyzer warnings are advisory by default; --strict promotes them to
errors for an explicitly chosen scope. Check-format fails for formatting
violations. A baseline/regression gate is not yet implemented: do not impose
--strict on the existing entire project without first assessing findings.
The runner checks tool versions but does not install tools, regenerate CMake,
run the build/tests, or run a CLion headless scan automatically.

## Agent expectations

Write clear, correct code without spending output tokens manually aligning it.
Run the formatter on touched first-party files, inspect the resulting diff,
perform static analysis as appropriate, compile and test relevant behavior.
Keep reports concise; consult per-TU logs only where useful. Preserve semantics
and ABI, do not rewrite unrelated files, and disclose any skipped validation.

