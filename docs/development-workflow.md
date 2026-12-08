# Development workflow

[Development board](https://github.com/users/tajemniktv/projects/8) is the operational source of truth. Repository issues track actionable work, the board stores capability and planning metadata, and the source, architecture docs, and validation records establish implementation facts. Do not maintain competing TODO lists or planning spreadsheets.

## Read the board

- **Capability inventory**: durable records, each with a unique capability ID. Draft items are reference records, not assigned work or promises. Search by ID; do not create duplicate records. An actual task references the capability ID.
- **Active development**: promoted tasks in the Now horizon. Ready is eligible, not claimed; Blocked needs a named prerequisite. A milestone tracking issue is not an implementation assignment.
- **Validation gaps**: existing or incompletely audited capabilities that lack scoped evidence.
- **Research shelf / Parked & later**: no automatic implementation authorization.
- **Milestones**: outcomes and explicit exit gates, not sprint dates.

The independent fields are Department, Subsystem, Work type, Implementation, Qualification, Horizon, Priority, Capability ID and Status. Implementation and Qualification describe the capability, not the task's work state. Unknown is not Missing; Documented is not Verified. A smoke test is not visual equivalence. Preserve qualified scope and provenance.

## Before changing source

1. Read the request and relevant existing issue, parent, dependencies, capability record, architectural contracts and prior validation. Check the local branch, worktree and concurrent work. Never reset or overwrite someone else's changes.
2. If no suitable issue exists, create one for the requested task, not for unrelated ideas. Specify objective, capability ID, scope, exclusions, prerequisites and acceptance criteria. Do not promote research or expand horizons without authorization.
3. Check the board and recent comments for active claims. Leave a short claim comment recording the working branch or checkout, scope and expected evidence; set Status to In progress. Re-read the issue and board before changing overlapping files. This is a coordination convention, not an atomic lock. If claims conflict, stop or use a disjoint slice. Keep at most two active tasks and one implementation lane by default.
4. For blocked work, set Blocked with the concrete prerequisite; do not begin implementation simply because a task is marked Ready. Keep work-in-progress limits unless the owner explicitly changes them.

## During and after work

- Make bounded changes. Record discovered bugs or research as separate backlog items rather than silently expanding the task.
- Record the exact revision, configuration, target adapter/driver when relevant, workload or input hashes, validation commands, outcomes and artifact locations. Distinguish current tests, prior evidence, skipped tests, unsupported features, provider fallback and untested paths.
- Use In review or Validation when appropriate; Done requires the explicit acceptance gates or owner-approved scope changes. A decision task can close with an accepted ADR; a research task can close with an evidence-backed rejection. A completed task does not automatically qualify an entire capability.
- Update the corresponding capability record's evidence, Implementation and Qualification only if justified. Do not relabel speculative work as missing, and do not close a milestone because a subset passes.
- Link the implementation commit or PR and validation artifacts. On interruption, leave a handoff comment with checkout/branch, what changed, unfinished steps, and evidence. Unclaimed or abandoned work does not become Done.
- Keep public issues free of credentials, sensitive data, private conversation links and machine-specific secrets.

## Agent access

Use the native GitHub issue tools or authenticated GitHub CLI. For example, on an authorized machine:

```sh
gh issue list -R tajemniktv/TajsEngine --state open
gh issue view 8 -R tajemniktv/TajsEngine --comments
gh project field-list 8 --owner tajemniktv --format json
gh project item-list 8 --owner tajemniktv --format json --limit 500
```

Use the actual issue number for each task. The project scope is required for board operations. If the installed CLI supports addressing fields by name, set the status using:

```sh
gh project item-edit 8 --owner tajemniktv --url ISSUE_URL --field Status --value "In progress"
```

Otherwise use the item, project, field and option IDs obtained from the current board. Never guess IDs or store tokens in the repository. If board access is unavailable, leave the issue comment and disclose that metadata could not be updated. Do not create another planning database as a workaround.
