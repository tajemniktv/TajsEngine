# Working on TajsEngine

TajsEngine is a private, personal engine under active development.

## Intent and vocabulary

Read the relevant [Design](docs/DESIGN.md) contracts and [vocabulary](docs/DESIGN.md#vocabulary)
first. Design defines intended behavior and the target architecture.
Surface consequential decisions before committing to them. Change a
guarantee only by explicit decision.

Before substantial work, read the [Roadmap](docs/ROADMAP.md). Use its
current objective and completion criteria to choose the next useful change
when the user leaves scope open. Follow explicit requests, including
research outside that objective. Keep such work bounded by the question
it answers. Milestone numbers impose no implementation order.

Use **Design vocabulary** even when existing code differs. Apply
[Conventions](docs/CONVENTIONS.md) for identifier style. When changing a concept
or its implementation, reconcile outdated names across affected types,
APIs, files, flags, UI, diagnostics, tests and docs. Update owned consumers
together. For example, use Scene for an authored hierarchy and World for live
state. Preserve a required spelling at a fixed interface boundary. Leave unrelated
names alone. Report blocked renames and the dependency.

## Planning and architectural review

Plan the active [objective](docs/ROADMAP.md#now) in detail. Keep later
milestones at the level of outcomes until the evidence clarifies their
dependencies. Use the existing issue or PR for the plan. A local change
with a clear check needs no separate planning document.

1. **Before implementation**, name the user operation, observed problem,
   relevant Design guarantees, owner and affected readers. Trace the current
   path. Separate demonstrated failures from predictions. State the decision
   this work should settle and what is out of scope.
2. **Define acceptance before measuring.** For each claim give the trigger,
   independent expectation, tolerance or invariant, control that exposes a
   wrong result and evidence to collect. Identify work that a correct
   implementation should avoid. If an issue could pass without triggering
   the suspected failure mode, sharpen it before proceeding.
3. **At the first divergence**, compare fixing the owner or removing the
   dependency with the proposed workaround. Name what can be deleted and
   what new state must stay synchronized. If an assumption fails, pause
   dependent changes, record the finding and revise the plan. Preserve the
   original criteria and explain any revision. Never lower a target to fit
   an observed result.
4. **After a substantial change**, review the combined diff against the
   original operation. Follow it through its consumers. Report which
   responsibilities moved, what disappeared, what complexity remains and
   why. Check whether the next planned change still follows from the result.
   Record the conclusion with the evidence before starting dependent work.

## Implementations and research

- Find the owner and callers first. Keep one authority for each responsibility.
  Extend or replace it. Do not keep redundant parallel implementations, registries
  or state models. A separate host, flag or `Experimental` label is no exception.
- Before adding a retry, cache or fallback, trace the failure to its owner.
  Check whether changing the representation or ownership removes the need
  for the extra path. Keep a required fallback and state when it applies.
- When replacing a path, move its callers, verify the required behavior and remove
  the superseded code, switches, registrations and build entries in the same
  change. Review its tests under the rules below. If a live dependency blocks
  removal, name it and state what would allow removal.
- Keep genuinely different algorithms and required fallbacks under the same
  owner. For example, TajsShadows can offer shadow maps and ray queries. Share
  definitions and infrastructure where valid. Preserve selectable controls for
  named comparisons. Record what varies, what stays fixed and what actually ran.
  Remove temporary controls when their documented purpose ends.
- Preserve independent references. Never deduplicate a reference by routing it
  through the logic it checks. Path Reference uses TajsPT, so agreement with
  it cannot qualify shared TajsPT code. Distinguish implemented, validated and
  unqualified behavior using [evidence](docs/DESIGN.md#qualification).

## Engineering and safety

- Keep the engine independent of editor and capture hosts. Route native input and
  windowing through `engine/platform/` and GPU operations through `engine/graphics/`.
- Put engine-aware commands in `application/` and reuse engine APIs. Add a separate
  executable only when the work needs process isolation.
- Do not add compatibility shims, aliases, dual writes, deprecation cycles or rollout
  flags for hypothetical users. Native project, Scene and asset formats may break.
  Reject incompatible schemas clearly. Do not maintain legacy native readers
  or migration chains. If a change strands TajsEngineLab, upgrade that project
  explicitly. Update checked-in fixtures and verify reopening with identities and
  references intact. Never reset a project to make it load.
- Preserve authored data, external originals and saved source archives. Validate
  staged changes before atomic publication. Preserve a recoverable baseline on
  failure. Reject stale completions and protect resources through their last use.
- Inspect the working tree before editing and review the final diff. Preserve
  concurrent edits, including in files you touch. Never reset, stash or overwrite
  others' work to simplify a change. If edits conflict, pause only the conflicting
  part and ask for resolution.
- Follow Conventions. Format touched first-party code with the pinned tools.
  Avoid unrelated formatting and bulk semantic fixes.

## Tests and delivery

- For a change [across systems](docs/DESIGN.md#working-across-systems),
  trace the user operation to its readers. State
  [what should change](docs/DESIGN.md#what-should-change) and what must
  remain valid. Check a fixed input, then let the result drive
  [the downstream workflow](docs/DEVELOPMENT.md#check-a-change-across-systems).
  Check work separately from output when claiming reuse or independence.
- An intentional approximation needs a suitable reference and explicit
  limits for the intended use. Keep the claim open if either is missing.
  A previous screenshot can miss the detail under study. Check
  [combined effects](docs/DESIGN.md#expected-visual-differences) before
  treating agreement at one stage as evidence for the whole.
- Before writing a test, name the plausible break and observable outcome. Exercise
  the real entry point against an independent expectation. For working behavior,
  show the check rejects a known bad case or temporary fault. Remove injected
  faults. Agreement between callers cannot qualify their shared helper. Flag
  open choices instead of freezing today's output.
- Extend an existing case when it covers the same risk. Consolidate redundant
  cases and remove tests for retired behavior. For each removal, identify the
  surviving check for each distinct failure or the retired guarantee. Preserve
  meaningful differences in entry point, provider, sequence, boundary conditions
  and independent evidence.
- Use the [development CLI](docs/DEVELOPMENT.md) and reuse preset directories and
  caches. Use `development` for everyday editor work.
- Put native tests under `tests/native/<subsystem>/`. Use the embedded GoogleTest
  registry and CTest labels, timeouts, graphics locks and skips. Keep Release test-free.
- Run focused checks and affected integrations. Report passes, failures, skips,
  unrun checks and limitations. A fallback cannot validate a provider that never
  ran. For performance claims, check equivalent output and work on a repeatable
  workload. When relevant, record results and a commit, PR or evidence link on
  the owning issue.

## Issues and board

Before marking work complete, map **each acceptance criterion** to the
tested revision, reproduction steps and observed result on the issue or
linked PR. Identify skipped, blocked and failed checks explicitly. Keep the
issue open while a required criterion fails or lacks evidence. Use
non-closing references such as `Refs #123` and avoid board transitions
that close partial work. An investigation can establish a negative result.
A follow-up can carry a known limitation only when the agreed scope permits
it and the safe boundary has been demonstrated.

Before advancing a milestone, review the results together on the integrated
revision. Inspect the evidence behind closed issues. Rerun checks affected
by later edits, including interacting changes. Record unresolved risks,
the next decision and its rationale on the tracking issue. Revise the
Roadmap if the evidence changes priorities or outcomes.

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

[README](README.md) covers first use. [Architecture](docs/ARCHITECTURE.md)
explains current boundaries, mechanisms and limitations. Keep procedures in
[Development](docs/DEVELOPMENT.md) and coding policy in Conventions. Update
implementation guidance when it becomes inaccurate. Report conflicts with
Design. Routine implementation changes need no prose update.

Update the Roadmap when a priority, dependency or milestone outcome changes.
Link the evidence for the affected claim and state what remains unverified.
Keep task lists and run details on the relevant issue or PR. Closing an issue
or merging an implementation alone cannot qualify a capability or select a
default.
