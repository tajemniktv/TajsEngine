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
python tools/tajs.py sanitizers
python tools/tajs.py coverage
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
`.codex/temp/validation`. Build and test phases distinguish passed, failed,
skipped, unavailable, interrupted, and not requested. An empty selection is
unavailable. A D3D12 capability skip remains visible in GoogleTest, CTest, and
JUnit. A missing required fixture or a fence timeout is a failure.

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

The coverage directory contains `latest.json`, `coverage.lcov` on success,
`tests.xml` when CTest writes a complete valid result, and per-run profiles and
logs. Failing cases remain in JUnit even when the collector rejects the coverage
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
[source layout](architecture.md) and [coding standard](coding-standard.md).
