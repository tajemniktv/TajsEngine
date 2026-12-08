# Development workflow

The [Overview](https://github.com/users/tajemniktv/projects/8/views/1) is the operational source of truth. Repository issues track actionable work; capability drafts describe the engine, including future ideas. Source, architecture docs and recorded validation establish implementation facts. Do not maintain a parallel TODO list.

## Board conventions

- **Area**: the owning engine domain. Describe finer subsystem detail in the item only when useful.
- **Work type**: Capability, Milestone, Feature, Bug, Research, Refactor, Validation, Audit, Decision or Task.
- **Status**: Backlog, Ready, In progress, In review, Validation, Blocked, Done or Parked. Ready means eligible, not claimed. Capability drafts need no workflow status.
- **Maturity**: Unknown, Missing, Proposed, Research, Partial, Implemented, Verified or Regression. Use it for capability records; Verified applies only to the documented test scope. Record smoke tests and other qualification details in evidence.
- **Priority**: P0 (critical/blocking), P1 (high), P2 (normal), P3 (low), Parked (intentionally unscheduled). Priority does not authorize work. No mandatory estimates, dates or iterations.

Use native GitHub issue numbers, PR links, parent issues, dependencies and milestones. Draft capabilities have project item IDs and links, not repository issue numbers. Existing bracketed names are legacy references; do not allocate new custom IDs. A capability, milestone or parked item is not an implementation assignment.

## Coordinate substantive work

1. Read the relevant issue or find an existing match by area, objective and scope. Check dependencies, contracts, evidence, the checkout and other active work. A minor, explicitly requested change does not require its own issue. Never overwrite another worker's changes.
2. The owner or one delegated coordinator is the sole writer for creating tasks, admitting work and changing workflow status. In a single-agent session the owner may delegate that role to the agent; concurrent workers use the same coordinator rather than self-admitting. All writers, including manual board edits, must respect this serialization. Do not hand off the role until pending writes are settled. If exclusive coordination is unavailable, do not create, claim or transition tasks concurrently.
3. Under that coordination, search all relevant issues (including closed) and the full board before creating a bounded task. Verify membership in Project #8 and add the existing issue if absent. If a create/add request has an uncertain result, reconcile by repository, title, scope and native issue number before retrying; if still uncertain, stop and ask the coordinator/owner to reconcile. If duplicates are discovered, choose one canonical issue, link the others and do not work from competing claims.
4. Before admitting work, read the current status, dependencies, claims and available slots. Keep at most two active tasks, including pending reservations, with at most one implementation lane by default. The coordinator records a claim/reservation comment with session/worker, scope, branch or checkout and expected evidence, then checks the expected status and writes In progress. Read back the comment and project status before granting admission; the worker starts only after that confirmation. A Blocked, Done or changed status must not be overwritten by a stale claim. Ready alone is not an admission grant.
5. Before every later status transition, the coordinator reads the current issue and board state, checks the intended transition against that state and writes and verifies it serially. Do not blindly retry a delayed or uncertain mutation; freeze conflicting admissions and reconcile first. If the comment and board disagree, treat the reservation as occupied until the coordinator confirms, releases or repairs it. GitHub's independent mutations are not an atomic lock or compare-and-swap; this is a single-writer operating convention, not a distributed locking service.

## Evidence and recovery

- Stay within the accepted scope. Record new problems separately rather than silently expanding the work or promoting parked ideas. Use Blocked with a named prerequisite.
- Record exact revision, configuration, adapter/driver where relevant, inputs, commands, outcomes and artifacts. Distinguish current evidence, previous evidence, skips, unsupported features and fallbacks. Smoke-tested does not mean visually equivalent or production-ready.
- Use In review or Validation when useful. Close only when the accepted gates pass (or the owner approves a scope change). A decision or research issue can finish with a justified rejection. Update the relevant capability's Maturity and evidence only when justified; do not mark a whole milestone Done on partial results.
- Link the commit or PR. On interruption leave a handoff with branch/checkout, changes, evidence and remaining work. The coordinator reconciles unfinished reservations and apparently abandoned claims against issue comments, status, branch/worktree and known worker/session activity. Do not assume that silence or elapsed time proves inactivity. If the worker is confirmed stopped or the owner authorizes takeover, record the release/takeover and reconcile the board before granting a new claim; otherwise keep the reservation and ask the owner. Preserve existing work.
- Keep public issues free of credentials, sensitive data and private conversation links.

## Agent access

Use native issue tools or authenticated GitHub CLI on an authorized machine. The Projects scope is required for board operations. Example POSIX shell commands (adapt quoting to your shell; set ISSUE_NUMBER to the actual task number):

```sh
gh issue view "$ISSUE_NUMBER" -R tajemniktv/TajsEngine --comments
gh api --paginate 'repos/tajemniktv/TajsEngine/issues?state=all&per_page=100' --jq '.[] | select(has("pull_request") | not) | {number,title,state}'
gh project field-list 8 --owner tajemniktv --format json
gh api graphql --paginate -f query='query($endCursor:String){user(login:"tajemniktv"){projectV2(number:8){items(first:100,after:$endCursor){totalCount pageInfo{hasNextPage endCursor} nodes{id content{... on Issue{number url title state} ... on PullRequest{url title} ... on DraftIssue{id title}} fieldValues(first:50){nodes{... on ProjectV2ItemFieldSingleSelectValue{name field{... on ProjectV2FieldCommon{name}}}}}}}}}}'
```

Follow every page until hasNextPage is false and compare item count with totalCount before using the result for coordination. If the inventory changes during paging, reconcile again under the single-writer convention. For a known issue, obtain its URL from the actual issue record. Only the coordinator may run the following writes, and only after the membership, claim and expected-state checks above:

```sh
# If the issue is absent from the full board:
gh project item-add 8 --owner tajemniktv --url "$ISSUE_URL"
# After confirming membership and a valid admission reservation:
gh project item-edit 8 --owner tajemniktv --url "$ISSUE_URL" --field Status --value "In progress"
```

Use current native project/item/field/option IDs with older CLIs that lack name-based editing. Read back every write. Do not guess IDs or store credentials. If board access is unavailable, report the gap and continue only read-only work or separately owner-approved, demonstrably non-overlapping work; do not invent a replacement planning database.
