# Working on TajsEngine

TajsEngine is a private research engine under active development, not a released product.
Do not introduce compatibility layers, migration machinery, deprecation cycles, feature flags
or experimental labels merely to protect hypothetical external users. Modify the Lab project directly when required.

Start with [Design](docs/DESIGN.md) for product intend, cross system contracts and engine terminology.
Use the terminology consistently throught the codebase, including existing types, APIs, filenames, UI, diagnostics and tests.
When modifying an area, reconcile obsolete vocabulary rather than introduce synonyms.

Read the relevant sections before designing a feature,
changing ownership or interpreting a default as intended behavior. Check the
implementation separately. Flag conflicts and open decisions explicitly.
Only edit `docs/DESIGN.md` when the user requests it or if it's warranted by the task.
If unsure, prefer to ask.

Maintain one authoritative production implementation for each architectural responsibility.
Replace superseded implementations instead of keeping parallel legacy paths.
Preserve independent reference implementations and deliberately selectable research algorithms
only where they serve a documented purpose

For foundation work, start with the relevant open failure and its Design
guarantee. Check the owning issue, later commits and focused tests for
what changed. Treat a repeated observation as confirmation. State what is
still unresolved and advance the next concrete check before proposing a new
audit.

New techniques are normal engine work. Distinguish implemented, validated and unqualified behavior through evidence, not permanent experimental namespaces or duplicate infrastructure.

When the intended behavior is genuinely undecided, surface the decision instead of inventing a permanent architecture or expanding the scope autonomously

Work from specification (DESIGN.md). When writing tests, name a plausible break
and an observable outcome BEFORE writing the test. Exercise the real entry
point with an independent expectation.
For already-working behavior, demonstrate that the test rejects a known bad
case or temporary fault. Agreement between consumers sharing a helper cannot
qualify the helper. If the expected behavior is an open design choice, flag
it instead of copying today's output into the test.

## Engineering rules

- Keep the engine independent of editor and capture hosts. Route native input and
  windowing through `engine/platform/` and GPU operations through `engine/graphics/`.
- Put engine-aware commands in `application/` and reuse engine APIs. Add a separate
  executable only when the work needs process isolation.
- Native project, Scene and asset formats may break. Do not maintain compatibility
  readers or general migration chains. If a change strands existing TajsEngineLab
  content, explicitly upgrade that project only. Update checked-in fixtures.
- Follow the [coding conventions](docs/CONVENTIONS.md). Format touched first-party
  code with the pinned tools. Avoid unrelated formatting and bulk semantic fixes.

## Validation and delivery

- Use the [development CLI](docs/DEVELOPMENT.md) and reuse preset directories and
  caches. Use `development` for everyday editor work.
- Put native tests under `tests/native/<subsystem>/`. Use the embedded GoogleTest
  registry and CTest labels, timeouts, graphics locks and skips. Keep Release test-free.
- Run relevant checks and report what passed, what was skipped and any limitations.
  When relevant, record the result and a commit, PR or evidence link on the owning issue.

## Issues and board

You can use [Project #8](https://github.com/users/tajemniktv/projects/8/views/1)
when useful. If board access fails, report it and continue.

- Keep issues finite. Consolidate overlaps, use sub-issues for substantial independent
  pieces and dependencies for genuine blockers. Keep validation with the work.
- Set Status to Backlog for unscheduled work or Todo for ready work. Status sync can
  close or reopen issues. Choose the primary Area from existing project options.
- Use native Type when it fits, including Feature for prototypes. Mirror issue Type
  in the temporary Work type field and clear both together. PRs can use Work type independently.
- Include archived items and follow pagination for bulk operations. Use the
  `issue_fields` feature header where required. Reconcile uncertain writes before retrying.

## Documentation

[README](README.md) covers first use. [Design](docs/DESIGN.md) owns intended
behavior and vocabulary. [Architecture](docs/ARCHITECTURE.md) explains current
system boundaries, mechanisms and limitations. Keep procedures in Development
and coding policy in Conventions - [DEVELOPMENT.md](docs/DEVELOPMENT.md). Keep implementation documentation current
when its guidance becomes inaccurate. If this exposes a design conflict,
report it and follow the Design editing rule above. Routine implementation
changes need no prose update.
