# Development validation and scanner policy

Run from an x64 Visual Studio developer shell with Python 3.11 or newer. The
Development preset is the local editor build. Debug adds debug-layer defaults.
Both embed GoogleTest. The Release presets disable `BUILD_TESTING` and package
only the runtime shaders and external tools used by the application.

```powershell
python tools/tajs.py doctor
python tools/tajs.py build --preset development
python tools/tajs.py test --list --subsystem ecs
python tools/tajs.py test --subsystem ecs --filter EcsWorld
python tools/tajs.py test --environment cpu --type native --batch
python tools/tajs.py validate --profile cpu
python tools/tajs.py validate --profile warp
python tools/tajs.py validate --profile desktop
python tools/tajs.py validate --profile cpu --instrumentation address
python tools/tajs.py validate --profile cpu --instrumentation coverage
python tools/tajs.py sanitizers
python tools/tajs.py coverage --keep-build
python tools/tajs.py benchmark ecs 100000 20
python tools/tajs.py format --files engine/ecs/world.h
python tools/tajs.py check-format --base origin/main
python tools/tajs.py analyze --base origin/main
```

`validate` configures and builds before running the selected CTest labels. The
`desktop` and `full` profiles enable `TAJS_INTERACTIVE_EDITOR_TESTS`. Use
`test` for an already built tree. CTest is the registration source for filters,
labels, skips, timeouts, graphics locks and JUnit results. CTest labels distinguish
`native`, `python`, and `workflow`, the owning subsystem, `cpu`, `warp`,
`hardware`, `offscreen`, or `desktop`, cost, and capability gates. CTest
schedules one case per process and serializes graphics work within its run.
The optional native batch uses one GoogleTest invocation selected from the same
CTest inventory. Prefer CTest for crash isolation and per-case timeouts.

Use the application's test mode directly when debugging or varying the adapter.
Discovery bypasses application startup and requires no project, window, shader,
or graphics device.

```powershell
.\cmake-build-clang-development\TajsEngine.exe --test --gtest_list_tests
.\cmake-build-clang-development\TajsEngine.exe --test --gtest_filter="EcsWorld.*"
.\cmake-build-clang-development\TajsEngine.exe --test --gtest_filter="RendererTextureSamplingGpu.*" --test-hardware --test-validation=gpu
```

`--test-validation=api` or `gpu` overrides the validation preset in tests that
expose a device override. Presentation and explicit WARP contracts keep their
specified adapters. `--test-artifacts DIRECTORY` retains fixture artifacts in a
chosen directory. With the default temporary path, failed fixtures retain their
paths and successful fixtures are cleaned up. The visibility pipeline can emit
extra render diagnostics with `--test-diagnostics DIRECTORY`.

Validation writes per-run JSON, subprocess logs, and a single JUnit report under
`.codex/artifacts/validation`. Build and test phases distinguish passed, failed,
skipped, unavailable, interrupted, and not requested. An empty selection is
unavailable. A D3D12 capability skip remains visible in GoogleTest, CTest, and
JUnit. A missing required fixture or a fence timeout is a failure.

After CPU coverage collection, the Windows CI job runs a separate WARP smoke
with Developer Mode enabled for the test. The smoke verifies the pinned NuGet
module, device creation, bounded texture sampling, and submission ownership. Run the same cases
locally, or select the `warp` profile for broader rendering qualification.

## Build lifetime and storage

Development is the canonical persistent editor and development build. Keep Debug
available for difficult debugging, and Release for occasional test-free
qualification. A preset is not a requirement to keep its build directory.
Instrumentation and test selection are separate: coverage and AddressSanitizer
use Development-like x64 builds, while the validation profile selects which
tests execute. They never reconfigure the normal Development build.

- Normal build and test commands retain their trees.
- The coverage and sanitizers commands, including the equivalent validate
  instrumentation options, automatically discard a successful build that the
  CLI created for disposable validation. Failed/interrupted builds remain
  available for investigation. A subsequent successful retry can discard them.
- Use --keep-build to keep a validation tree for subsequent tests/debugging.
  Existing IDE/direct-CMake trees are not adopted or automatically deleted.
- Use build --preset release --temporary for on-demand build-only Release
  qualification with a retained log and JSON result. Debug/other non-default
  builds also support --temporary. Development is never disposable.
- Normal CMake, IDE and native test entry points remain available.

The following commands preview generated-data cleanup; add --apply to execute it
after ensuring that the relevant IDE, engine, debugger, CMake, and Ninja jobs
are idle.

```powershell
python tools/tajs.py clean --stale --preset development --preset release
python tools/tajs.py clean --reports
python tools/tajs.py clean --temporary
python tools/tajs.py clean --temporary --preset release
python tools/tajs.py clean --temporary --older-than-days 7
```

Stale cleanup checks the existing Ninja output graph, removes obsolete CMake
object/dependency files, and recognizes byte-identical copies of the old
standalone-test runtime DLLs. It does not remove current objects, debug symbols
or arbitrary fixture outputs. Reconfigure after source changes so the graph is
current before cleaning. Temporary cleanup defaults to ASan and coverage;
select Debug, Release or an MSVC variant explicitly if desired. Build ownership
is checked against the source tree. No unrestricted path or development-tree
deletion is accepted. An age filter is optional and is evaluated only when
explicit cleanup is requested; there is no background deletion.

The CLI uses per-preset locks outside the build trees. Direct IDE/CMake/native
operations do not participate in those locks. Do not run cleanup concurrently
with them. If a CLI process was killed, verify it and its children are no longer
running before removing its stale lock.

Artifacts are stored independently at .codex/artifacts/validation and
.codex/artifacts/coverage. Existing legacy coverage results are moved to
coverage/legacy-* before explicitly deleting an old coverage build. Their
original paths and recorded revisions are historical provenance, not live paths.
The exact legacy executable is retained only when its hash matches the recorded
identity. Neither cleanup nor disposal removes the shared downloaded graphics
toolchain or project data.

## Tool responsibilities and merge policy

- Clang-format and the pinned Clang-tidy configuration own C++ style and compiler-oriented analysis. Do not reformat unrelated code or mechanically apply analyzer suggestions.
- CodeScene measures maintainability and change risk; it is not a correctness gate. SonarQube Cloud supplies complementary C++/Python analysis. CodeQL remains the primary semantic security scanner. Semgrep complements CodeQL where its rules match our actual trust boundaries. Codacy has been disabled to avoid redundant style and complexity reports.
- Codecov presents scoped CPU test execution coverage, not shader coverage or proof of correctness. No coverage percentage or external maintainability score is required for merging during calibration.
- Confirmed runtime defects, memory safety failures and deterministic regression tests take precedence over a dashboard rating. Do not mark new scanner checks required until they have been qualified. Report tool errors and skipped checks separately.

### CodeScene

Enable configuration as code in the project's Delta Analysis settings. The repository's `.codescene/custom-quality-gates.json` uses first-match path scopes. Critical structural rules remain enabled for ordinary first-party engine, editor and tool code; graphics/renderer code, tests, fixtures, branding and vendored code do not have PR health gates during calibration. Project analysis remains useful for tracking hotspots, including rendering code if it is in the project's analysis scope. No perfect-health, hotspot-decline, advisory-rule, goal or ownership gate is enabled. Revisit after observing the new PR feedback.

`.codescene/code-health-rules.json` adjusts cyclomatic complexity warnings to 20 generally and 25 for graphics/renderer/tests. These are starting calibration points, not statements that any particular complexity is safe. Changes to thresholds change the interpretation of historic scores; establish a fresh baseline rather than comparing unlike configurations.

See [quality gate documentation](https://codescene.io/docs/guides/pr-integration/integrate-into-ci-cd.html) and [code health rule configuration](https://codescene.io/docs/guides/technical/code-health.html). The PR configuration may not take effect until it is present on the target branch. Verify the applied profile and matched paths after merging.

### SonarQube Cloud

Automatic analysis uses `.sonarcloud.properties`; the future CI scanner uses `sonar-project.properties`. Both restrict source scope to first-party code. CFamily does not support sonar.tests, so C++ tests are included as main sources (and count toward analyzed LOC) but excluded from coverage metrics. Python test files are classified separately using sonar.test.inclusions. The source and test inclusions/exclusions are disjoint. Do not activate both analysis modes at once. These properties do not set quality profiles or quality gates.

In the SonarQube Cloud organization, if the plan permits, copy the built-in C++ profile to a TajsEngine profile and assign it to the project. Qualify rules against real findings before adjusting them; retain correctness/security rules with demonstrated signal. For the gate, use new-code conditions; no duplication/coverage threshold yet. Keep the GitHub check advisory until the results have been triaged.

PR [#187](https://github.com/tajemniktv/TajsEngine/pull/187) includes examples worth reviewing:
- Five failure annotations demanded sequential consistency instead of explicitly chosen atomic memory ordering. Review the happens-before contract; do not mechanically change acquire/release/relaxed to seq_cst. Prefer contextual review or disable the blanket rule in a custom profile if available.
- Windows SDK LARGE_INTEGER QuadPart union reads triggered type-punning warnings under automatic analysis's emulated SDK. Check against the actual Windows headers and ABI; mark verified false positives individually.
- Generic exceptions, nested conditionals, separate declarations, emplace_back and struct field counts are mainly maintainability suggestions; avoid duplicate enforcement of the pinned coding standard.
- A reported unbalanced lock/unlock, raw delete and noexcept move contract warrant independent review. Do not dismiss them merely because other findings are noisy.

When hosted native build qualification is complete, replace automatic analysis with a CI-based Windows scan using the real compilation database or build wrapper. Pass `-Dsonar.cfamily.compile-commands=<actual build compile_commands.json>` in the CI job. The token must be a GitHub secret; do not commit it. The scanner must have access to the matching SDK/headers. Compare coverage of analysis before switching; do not silently drop translation units.

### Semgrep

Retain for now as a complementary security scanner, not a mandatory merge check. `.semgrepignore` excludes only non-owned/generated artifacts, not first-party tooling or tests. It cannot change cloud rule modes.

In [Semgrep Unified Policies](https://semgrep.dev/orgs/tajemniktv), target TajsEngine. Start rules in Monitor mode, promote independently qualified high-signal rules to Comment, then only proven severe rules to Block. If the account uses legacy policies, set the equivalent rule modes. Disable or narrow hook-specific rules to actual hook files; the engine's profiling tools are not agent hooks.

PR #187 rules to calibrate (search the full rule IDs in the dashboard):
- `B404` (subprocess import), `B603` (process without shell), `dangerous-subprocess-use-audit`: Monitor generic matches in local tooling. Preserve real untrusted executable/argument flow and shell-injection detection.
- `hooks-path-traversal-python`: remove from ordinary engine/tool scopes; apply only where the actual hook threat model exists.
- `path-manipulation`: retain for asset/project/archive input boundaries; review rather than block local CLI output paths. Scope exceptions to the rule and demonstrated trust boundary, never exclude all of tools or engine.

Use formal false-positive/accepted-risk triage (with rationale) for verified exceptions. Explicit argv and shell=False alone do not prove an execution boundary safe: imported projects or network data must not acquire local process-launch authority. If Semgrep adds no unique actionable findings after calibration, reconsider keeping it rather than running a second noisy SAST.

### LLVM coverage and Codecov

The `coverage` preset instruments Windows x64 first-party code in an independent
build directory. The AddressSanitizer preset uses its own build directory and
runs the CPU-native scope by default. It checks first-party memory accesses.
MSVC STL container annotations are disabled for ABI compatibility with
unmodified dependency libraries. The preset also disables Clang's Windows
use-after-return instrumentation after a rethrow crashed in the Windows C++
unwinder. Heap, stack and use-after-scope instrumentation remain enabled. Keep
both presets out of timing comparisons.

The coverage collector selects the intersection of CTest's `native` and `cpu`
labels. It reuses the host, stages discovery profiles separately, and expects
one fresh LLVM raw profile per selected test process. Each filename contains a
test identity as well as a process identifier so Windows PID reuse cannot merge
separate cases. The collector merges with the matching
`llvm-profdata`, exports against the exact instrumented executable with
`llvm-cov`, and checks the executable SHA-256 and Git source identity at both
ends. Test translation units are instrumented so template bodies in engine
headers remain measurable. LCOV keeps repository-relative production lines and
excludes test implementation, the test entry point, generated code and
GoogleTest. Shader execution, desktop paths and GPU cases fall outside this scope.

```powershell
python tools/tajs.py coverage --jobs 4 --cmake-arg=-DTAJS_GRAPHICS_DOWNLOADS=OFF
```

The independent .codex/artifacts/coverage directory contains latest.json,
coverage.lcov on success, tests.xml when CTest writes a complete valid result,
and run-specific JSON, logs, indexed profiles and LCOV. The matching instrumented
executable is archived by SHA-256 so the indexed profile remains useful after
the build tree is removed. Re-export against matching source and LLVM tools;
the archived executable is coverage evidence, not a standalone runtime package.

After successful merge, export, binary/source identity checks and report
publication to the local artifact store, redundant .profraw files (including
discovery profiles) are discarded. Use --keep-raw-profiles for an explicit
exception. Completed failed/interrupted raw history has a default 1 GiB budget;
the newest runs are retained if they fit. Incomplete runs and explicitly pinned
raw data are not pruned. Logs, JUnit, JSON, LCOV, indexed profiles and archived
binaries are not subject to that raw-data budget. Historical successful raw
profiles can also be pruned with clean --reports --apply. CI opts into
--keep-build because its later Python diagnostics tests reuse that tree.

Failing cases remain in JUnit even when the collector rejects the coverage
export. Keep the checkout and ignored toolchain inputs stable during the run.
Start/end fingerprints can miss a change that is subsequently reverted.

The Windows workflow publishes LCOV and the single CTest JUnit report to
Codecov with the `windows-native-cpu` flag. The JUnit upload is eligible even
when tests fail. GoogleTest XML from direct runs stays local to avoid counting
the same tests twice. The publishing job uses OIDC on trusted repository refs.
Fork PRs keep their GitHub artifacts. Codecov transport and statuses are advisory.

The unified binary links and maps a larger set of source files. This starts a
new baseline after the former portable ECS and Windows CPU smoke flags.
Historical reports from either scope have different denominators and should be
compared only within their original scope.

Current application ownership and fixture conventions are in the
[source layout](../architecture.md) and [coding standard](../guides/coding-standard.md).
