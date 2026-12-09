# Development validation and scanner policy

This is the initial foundation, not a comprehensive validation suite. Local and CI execution share the same command and build presets. Existing analysis and test tools remain independently usable. Do not equate missing evidence with passing validation.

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

### Codecov

The workflow uploads only the explicit LCOV report with a scope flag. Codecov statuses are informational and omitted for flags not freshly uploaded; no stale carryforward, PR comments or per-line annotations. A separate publishing job uses OIDC only for trusted repository uploads and executes no project build or tests. Fork PRs retain GitHub coverage artifacts without granting an OIDC token or uploading to Codecov. Verify that Codecov has enabled the GitHub repository and that OIDC uploads are accepted. Upload failure is visible but non-blocking; the build/test/export stages and GitHub artifacts remain independent. Do not set external scanner or coverage checks as required during qualification.

## Development CLI foundation

Use Python 3.11 or newer. Run from the repository root in an environment with the CMake preset toolchain available. On Windows, use an x64 Visual Studio developer shell with clang-cl and its matching LLVM coverage tools.

```powershell
python tools/tajs.py doctor
python tools/tajs.py format --files engine/ecs/world.h
python tools/tajs.py check-format --base origin/main
python tools/tajs.py analyze --base origin/main
python tools/tajs.py coverage --scope ecs-portable
python tools/tajs.py coverage --scope windows-cpu --jobs 4
```

The first scope uses the portable ECS core test and no graphics toolchain. The second uses a small explicit Windows CPU test suite, not a full editor or renderer test suite. No golden fixtures, hardware GPU or interactive desktop are required. Separate presets/build directories keep instrumentation out of normal builds and performance benchmarks. The portable presets use separate platform-specific build directories (cmake-build-ecs-coverage-linux and cmake-build-ecs-coverage-windows); the native preset uses baseline x64 clang-cl and LLD. CMake's opt-in TAJS_COVERAGE targets instrument first-party C++ and the test harnesses; vendored libraries are not instrumented. First-party wrappers compiled into vendor codec targets are not yet included.

To use an existing verified graphics cache from another worktree, pass:
```powershell
python tools/tajs.py coverage --scope windows-cpu --cmake-arg=-DTAJS_GRAPHICS_TOOLCHAIN_DIR=E:/dev/TajsEngine/.codex/tools/graphics --cmake-arg=-DTAJS_GRAPHICS_DOWNLOADS=OFF
```

Every run uses fresh LLVM raw profiles (binary/process-specific filenames), merges each test profile separately with matching llvm-profdata, exports LCOV using that test executable, and merges only line records by source path and line number. Function/branch mappings remain in the per-binary raw reports; combining LLVM profiles from distinct binaries can produce function-hash mismatches. Output paths are normalized to repository-relative first-party paths. Reports live under the preset build directory's coverage folder: latest.json, coverage.lcov on success, and run-specific raw profiles, logs, per-test merged profiles, raw LCOV and CTest JUnit XML. The JSON records scope, start revision and dirty state, source fingerprints, duration, coverage metrics and failure stage. Before and after collection, Git metadata and visible tracked/untracked changes are fingerprinted. If the source state differs or metadata cannot be verified, the collector preserves the failure report and does not publish LCOV. Keep the checkout and ignored build inputs stable during collection: endpoint snapshots cannot detect a change that is made and reverted between them, or changes to ignored external inputs. JUnit parsing is limited to 16 MiB UTF-8 reports without DTD/entity declarations. The denominator is instrumented/mapped code linked into those selected binaries, not all repository source. Results from different scopes are not comparable as a global score.

The GitHub workflow runs portable ECS coverage on relevant PR/main changes and broader native CPU coverage on main/manual runs. Hosted Windows compatibility must be qualified; no self-hosted public PR execution. Build and coverage collection fail on actual execution failures; Codecov transport is advisory. The hosted runner must provide the appropriate LLVM, CMake and Windows compiler/SDK; the workflow deliberately fails rather than claiming unsupported execution passed.

## Next increments

Extend the CLI with execution profiles, dependency-aware validation, bounded concurrency, normalized diagnostics/fingerprints, JSON/SARIF, sanitizer presets (ASan/UBSan and portable TSan), full CTest labels, compiler matrix and CI-based SonarQube. Keep tests and rendering contracts independent of golden-image stability. Add broader asset and graphics coverage only once test classification, runner capabilities and fixture provisioning are explicit.

## Initial local qualification

Windows 11 x64, clang-cl/LLVM 22.1.3, CMake 4.5.1, base revision 4737ed3 plus this change:

- Portable ECS: 1/1 test; 423/463 unique mapped source lines (91.36%), three files.
- Native Windows CPU: 6/6 tests; 1,998/7,127 unique mapped source lines (28.03%), 36 files. The selected tests cover ECS core/world, log history, material parameters, ray acceleration and asset codecs.
- Both reports exported using matched per-binary profiles with no LLVM export warnings. Incremental configure/build/test/export took approximately 0.7 seconds (portable) and 2.9 seconds (native); clean native builds are substantially more expensive.
- A clean baseline x64 native build initially exposed missing SSE4.1/AVX2 flags in libwebp's MSVC-compatible SIMD source files. The fix is scoped to those specialized translation units; upstream CPU dispatch is retained. The native codec test passed.
- Three collector unit tests passed; Codecov's YAML validator accepted the configuration. The authenticated scanner settings, CodeScene cloud parser, hosted runner and actual Codecov upload remain to be verified.

## Hosted workflow activation

On 2026-12-09 the repository Actions permission API returned `enabled: true, allowed_actions: local_only`. Coverage runs 48311877063 and 48312343624 ended in startup_failure with zero jobs. This policy excludes the external actions used by the workflow. Do not switch to unrestricted Actions. Under Settings > Actions > General > Actions permissions, select the option allowing repository/organization actions and specified external actions, if permitted by the organization policy. Allow only the following exact pinned references (or allow GitHub-authored actions and only the pinned Codecov action):

- `actions/checkout@d23441a48e516b6c34aea4fa41551a30e30af803`
- `actions/download-artifact@018cc2cf5baa6db3ef3c5f8a56943fffe632ef53`
- `actions/github-script@ed597411d8f924073f98dfc5c65a23a2325f34cd` (nested dependency of the pinned Codecov composite action)
- `actions/setup-python@ece7cb06caefa5fff74198d8649806c4678c61a1`
- `actions/upload-artifact@b7c566a772e6b6bfb58ed0dc250532a479d7789f`
- `codecov/codecov-action@303a32d7a59b442fa8d48b6a1cc6825c09c847a5`

Repository permissions were not changed by this PR. On the follow-up review, the repository reported allowed_actions: all, so the previous local_only blocker was removed by the maintainer. A fresh workflow run is needed to qualify hosted execution. Check whether the project accepts Codecov OIDC uploads once the workflow starts. Do not require the coverage status before hosted qualification succeeds.

## Requalification after merging current main

At revision 1c70178 (merged main 3d217af, including diagnostics PR #187), both local coverage scopes passed again: portable 423/463 unique mapped lines, 1/1 test; Windows CPU 2,200/7,589 unique mapped lines (28.99%), 39 source files, 6/6 tests. The native run took 54.36 seconds including recompilation after the merge. All root first-party executables now receive coverage instrumentation/runtime linkage so the newly added diagnostics executables are covered when built. Full editor/diagnostics executable builds are not part of this smoke qualification.

## Review follow-up

- Use separate portable Windows/Linux CMake trees and explicitly reject ARM64/ARM64EC before linking the Windows x64 coverage runtime.
- Keep CFamily tests visible in SonarQube, restore ordinary dependency/output exclusions in Semgrep, and include the Codecov nested action in the exact-pin allowlist.
- Refactor LCOV parsing and CLI dispatch into narrower helpers without relaxing CodeScene's configured critical rules. Use explicit raw profile paths for cross-version LLVM compatibility (directory input previously worked with LLVM 22.1.3).
- Preserve failure evidence if Git metadata collection fails; reject stale coverage on detectable source changes. The test runner accepts trusted local toolchain overrides and invokes argument arrays without a shell. Logging does not execute commands; don't shell-quote argv values. No additional privileges are exposed to imported assets or network callers. JUnit is a local CTest output; reject oversized input and DTD/entity declarations without introducing a runtime dependency.
- Keep the collector tests package-based; use `python -m unittest discover -s tools/development -t tools -p "test_*.py"`.

Local review requalification (on the PR branch, Windows LLVM 22.1.3/CMake 4.5.1): eight collector unit tests passed; the new isolated Windows portable build passed 1/1 test and exported 423/463 unique mapped lines. The native CPU build passed 6/6 tests and exported 2,200/7,589 lines across 39 files. Both runs verified identical start/end source-state fingerprints and exported without mismatch diagnostics. Native GPU/interactive and full editor tests are outside this review scope.
