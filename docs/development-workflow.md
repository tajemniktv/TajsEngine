# Development workflow

TajsEngine is a personal hobby project. [GitHub Issues and the development board](https://github.com/users/tajemniktv/projects/8/views/1)
help us understand the engine and choose work; they are not prerequisites for making progress.

## Everyday development

1. Understand the requested outcome.
2. Reuse an existing issue or create one when useful. Small fixes and experiments can start without one.
3. Implement the requested change, respecting existing architecture, dependencies and other active work.
4. Validate the relevant behavior. Report what passed, what was not tested, and any important limitations.
5. When relevant, update the issue with the result and a commit, PR or evidence link.

Keep issue descriptions as short as the task allows. Record scope or acceptance criteria when they clarify the work.
If work is interrupted or shared with another agent, leave enough context to resume safely. Check for overlapping
changes before editing; do not overwrite another person's or agent's work. Reconcile uncertain GitHub writes before retrying.

## Using the board

- Use Status to show whether work is unscheduled (Backlog) or ready to pick up (Todo).
  Type is optional. Use Feature for implementation work, including prototypes, and Research for investigation.
  Keep validation in the owning issue or PR rather than opening a separate Verification ticket. Tickets
  describe finite work.
- Area is a project-specific field in Project #8, not an account-wide issue field. Add the ticket to the project
  when useful and choose its primary subsystem. Use the existing Area options and their descriptions.
  Repository Views do not filter by this project-only field; use Project views for subsystem filtering.
- Consolidate overlapping scopes into one ticket and preserve their evidence. Use sub-issues for substantial
  independently trackable pieces of a finite outcome, and dependencies only for genuine blockers. Split distant
  work when its implementation needs it, not in advance. Use native Duplicate with its canonical issue.
  Status sync can close or reopen issues; change state intentionally. Archived items are existing records.
- Milestones describe achievable development outcomes. Keep wanted but unscheduled work in Backlog.
  Close delivered scopes as Done and scopes no longer planned (including superseded work) as Not planned, or use
  Duplicate where appropriate. Historical evidence in closed tickets is scoped to its recorded revision, not proof
  of current functionality. Do not maintain a separate permanent capability inventory in Issues.
- Use project Area for subsystem ownership and native Type for classification when assigned; do not duplicate
  either as labels. Optional labels identify cross-cutting concerns. For issues, the temporary project Work type
  field mirrors native Type for reliable filters, including clearing it when Type is unset. PRs may use Work type
  independently because they have no native issue Type.

Use the GitHub UI, native tools or authenticated CLI. For bulk operations, include archived items and follow pagination;
for issue-field GraphQL requests, use the issue_fields feature header where required. Do not expose credentials.
If board access is unavailable, report the gap and continue the requested work safely.

No mandatory reservations, coordinator role, work-in-progress quotas, sprint estimates or recurring status reports.
Add a process only when actual development demonstrates that it solves a problem.
