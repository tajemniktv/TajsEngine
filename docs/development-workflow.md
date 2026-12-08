# Development workflow

The [Overview](https://github.com/users/tajemniktv/projects/8/views/1) is the operational source of truth. Repository issues include actionable work, milestones, and capability inventory records describing the engine, including future ideas. A capability issue is a reference record, not a work assignment. Source, architecture docs and recorded validation establish implementation facts. Do not maintain a parallel TODO list.

## Board conventions

- **Area**: the owning engine domain. Use the matching repository `area:` label on issues and PRs; the native Labels column is shared with the project. Keep the Area grouping field consistent when changing classification.
- **Work type**: Capability, Milestone, Feature, Bug, Research, Refactor, Validation, Audit, Decision or Task. Use the corresponding `kind:` label on issues and PRs. Use a matching native issue type when available; Task, Bug and Feature are currently built in. Specialized kind labels cover types not available in the account. Do not assign a misleading native type merely to fill a field.
- **Status**: Backlog, Todo, In progress, In review, Done, Not planned or Duplicate. Match the native issue status. Todo means eligible, not claimed. Use native issue dependencies for blocked work and Priority: Parked for deferred work. Keep unassigned capability records in Backlog rather than admitting them to work. Done, Not planned and Duplicate close issues; use them only intentionally.
- **Maturity**: Unknown, Missing, Proposed, Research, Partial, Implemented, Verified or Regression. Use it for capability records; Verified applies only to the documented test scope. Record smoke tests and other qualification details in evidence.
- **Priority**: P0 (critical/blocking), P1 (high), P2 (normal), P3 (low), Parked (intentionally unscheduled). Priority does not authorize work. No mandatory estimates, dates or iterations.

Use native GitHub issue numbers, PR links, parent issues, dependencies and milestones. Use native issue numbers for capabilities as well as tasks; existing bracketed names are legacy references, not a second ID system. A capability, milestone or parked item is not an implementation assignment.

Labels are the repository-wide shared metadata. The existing project Area and Work type fields support grouping and filtering; they are not independently auto-synchronized with labels. Update the matching label and field together when classifying or reclassifying an item. Preserve unrelated labels. Apply Priority and Maturity only where meaningful; neither a capability type nor priority authorizes implementation.

## Coordinate substantive work

1. Read the relevant issue or find an existing match by area, objective and scope. Check dependencies, contracts, evidence, the checkout and other active work. A minor, explicitly requested change does not require its own issue. Never overwrite another worker's changes.
2. The owner or one delegated coordinator is the sole writer for creating tasks, admitting work and changing workflow status. In a single-agent session the owner may delegate that role to the agent; concurrent workers use the same coordinator rather than self-admitting. All manual writers, including manual board edits, must respect this serialization. GitHub can update native statuses on assignments, linked PRs and closure; such automation is not a worker reservation or admission grant. Do not hand off the role until pending writes are settled. If exclusive coordination is unavailable, do not create, claim or transition tasks concurrently.
3. Under that coordination, search all relevant issues (including closed) and the full board before creating a bounded task. Verify membership in Project #8 and add the existing issue if absent. If a create/add request has an uncertain result, reconcile by repository, title, scope and native issue number before retrying; if still uncertain, stop and ask the coordinator/owner to reconcile. If duplicates are discovered, choose one canonical issue, link the others and do not work from competing claims.
4. Before admitting work, read the current status, dependencies, claims and available slots. Keep at most two active tasks, including pending reservations, with at most one implementation lane by default. The coordinator records a claim/reservation comment with session/worker, scope, branch or checkout and expected evidence, then checks the expected status and writes In progress. Read back the comment and project status before granting admission; the worker starts only after that confirmation. Unresolved blocking dependencies, closed issues and changed statuses must not be overridden by a stale claim. Todo alone is not an admission grant.
5. Before every later status transition, the coordinator reads the current issue and board state, checks the intended transition against that state and writes and verifies it serially. Do not blindly retry a delayed or uncertain mutation; freeze conflicting admissions and reconcile first. If the comment and board disagree, treat the reservation as occupied until the coordinator confirms, releases or repairs it. GitHub's independent mutations are not an atomic lock or compare-and-swap; this is a single-writer operating convention, not a distributed locking service.

## Evidence and recovery

- Stay within the accepted scope. Record new problems separately rather than silently expanding the work or promoting parked ideas. Record blocking prerequisites as native issue dependencies and leave unadmitted blocked work in Backlog.
- Record exact revision, configuration, adapter/driver where relevant, inputs, commands, outcomes and artifacts. Distinguish current evidence, previous evidence, skips, unsupported features and fallbacks. Smoke-tested does not mean visually equivalent or production-ready.
- Use In review for review and validation. Close only when the accepted gates pass (or the owner approves a scope change). A decision or research issue can finish with a justified rejection. Update the relevant capability's Maturity and evidence only when justified; do not mark a whole milestone Done on partial results.
- Link the commit or PR. On interruption leave a handoff with branch/checkout, changes, evidence and remaining work. The coordinator reconciles unfinished reservations and apparently abandoned claims against issue comments, status, branch/worktree and known worker/session activity. Do not assume that silence or elapsed time proves inactivity. If the worker is confirmed stopped or the owner authorizes takeover, record the release/takeover and reconcile the board before granting a new claim; otherwise keep the reservation and ask the owner. Preserve existing work.
- Keep public issues free of credentials, sensitive data and private conversation links.

## Agent access

Use native issue tools or authenticated GitHub CLI on an authorized machine. The Projects scope is required for board operations. Example POSIX shell commands (adapt quoting to your shell; set ISSUE_NUMBER to the actual task number):

```sh
gh issue view "$ISSUE_NUMBER" -R tajemniktv/TajsEngine --comments
gh api "repos/tajemniktv/TajsEngine/issues/$ISSUE_NUMBER" --jq '{number,state,status,type,labels:[.labels[].name]}'
gh api --paginate 'repos/tajemniktv/TajsEngine/issues?state=all&per_page=100' --jq '.[] | select(has("pull_request") | not) | {number,title,state}'
gh project field-list 8 --owner tajemniktv --format json
gh api graphql --paginate -f query='query($endCursor:String){user(login:"tajemniktv"){projectV2(number:8){items(first:100,after:$endCursor){totalCount pageInfo{hasNextPage endCursor} nodes{id content{... on Issue{number url title state} ... on PullRequest{url title} ... on DraftIssue{id title}} fieldValues(first:50){nodes{... on ProjectV2ItemFieldSingleSelectValue{name field{... on ProjectV2FieldCommon{name}}}}}}}}}}'
```

Follow every page until hasNextPage is false and compare item count with totalCount before using the result for coordination. If the inventory changes during paging, reconcile again under the single-writer convention. For a known issue, obtain its URL from the actual issue record. Only the coordinator may run the following writes, and only after the membership, claim and expected-state checks above. Choose a real existing area and kind label; the examples are placeholders, not new label names:

```sh
# If the issue is absent from the full board:
gh project item-add 8 --owner tajemniktv --url "$ISSUE_URL"
# For a new classification, use existing matching labels (remove obsolete area/kind labels if reclassifying):
gh issue edit "$ISSUE_NUMBER" -R tajemniktv/TajsEngine --add-label "$AREA_LABEL,$KIND_LABEL"
# After confirming membership and a valid admission reservation:
gh project item-edit 8 --owner tajemniktv --url "$ISSUE_URL" --field Status --value "In progress"
```

Enable the project's built-in **Sync with issue status** workflow in the GitHub UI (Project > Workflows > Statuses). The sync setting is not exposed in the public GraphQL mutations available here. Verify native issue and project status after any transition; if sync is off or the values diverge, the coordinator reconciles the native issue and project item explicitly before admitting work. Do not assume matching names alone enable sync. Use current native project/item/field/option IDs with older CLIs that lack name-based editing. Read back every write. Do not guess IDs or store credentials. If board access is unavailable, report the gap and continue only read-only work or separately owner-approved, demonstrably non-overlapping work; do not invent a replacement planning database.

If a native status must be set explicitly, discover the IDs from the actual repository, then use the guarded single-writer transition procedure above. Example read and mutation shapes:

```sh
gh api graphql -f query='query{repository(owner:"tajemniktv",name:"TajsEngine"){planningStatuses(first:25){nodes{id name}}}}'
gh api graphql -f query='mutation($issue:ID!,$status:ID!){setIssueStatus(input:{issueId:$issue,statusId:$status}){issue{id status{name}}}}' -f issue="$ISSUE_NODE_ID" -f status="$STATUS_NODE_ID"
```

Do not use a closed-status ID for an open task without intending to close it. For repository-level views, filter capability records out of daily work with `-label:"kind:capability" -label:"kind:milestone"`; the full Overview intentionally includes them.
