# Development workflow

The [Overview](https://github.com/users/tajemniktv/projects/8/views/1) is the operational source of truth. Repository issues include actionable work, milestones, and capability inventory records describing the engine, including future ideas. A capability issue is a reference record, not a work assignment. Source, architecture docs and recorded validation establish implementation facts. Do not maintain a parallel TODO list.

## Board conventions

- **Area**: native issue field for the owning engine domain. Use the existing values; describe finer subsystems in the body only when useful.
- **Type**: native issue type: Capability, Milestone, Feature, Bug, Research, Refactor, Validation, Audit, Decision or Task.
- **Status**: Backlog, Todo, In progress, In review, Done, Not planned or Duplicate. Native issue and project statuses synchronize. Todo means eligible, not claimed. Use native dependencies for blocked work and Priority: Parked for deferred work. Keep unassigned capability records in Backlog. Done, Not planned and Duplicate close issues; use them only intentionally.
- **Maturity**: native issue field: Unknown, Missing, Proposed, Research, Partial, Implemented, Verified or Regression. Set it primarily for capability records. Verified applies only to the documented test scope; keep qualification details in evidence.
- **Priority**: native issue field: P0 (critical/blocking), P1 (high), P2 (normal), P3 (low), Parked (intentionally unscheduled). Priority does not authorize work. No mandatory estimates, dates or iterations.

Area, Priority and Maturity are linked native issue fields in Project #8; a change to the underlying issue field is visible in both places. Use native issue Type and native IDs, PR links, parent issues, dependencies and milestones. Existing bracketed names are historical references, not another ID system. A capability, milestone or parked item is not an implementation assignment.

PRs do not support issue types or custom issue fields. Link the corresponding issue and use existing area: and kind: labels where useful. Existing issue labels remain optional search facets, not authoritative duplicates of native fields or types. Keep the project Work type equal to native Type as a temporary compatibility field: native type and label queries have omitted #42 despite correct issue metadata. Use Work type for project filters until the indexing defect is resolved. Preserve unrelated labels. Do not maintain a second classification solely to mirror native issue fields.

## Coordinate substantive work

1. Read the relevant issue or find an existing match by area, objective and scope. Check dependencies, contracts, evidence, the checkout and other active work. A minor, explicitly requested change does not require its own issue. Never overwrite another worker's changes.
2. The owner or one delegated coordinator is the sole writer for creating tasks, admitting work and changing workflow status. In a single-agent session the owner may delegate that role to the agent; concurrent workers use the same coordinator rather than self-admitting. All manual writers, including manual board edits, must respect this serialization. GitHub can update native statuses on assignments, linked PRs and closure; such automation is not a worker reservation or admission grant. Do not hand off the role until pending writes are settled. If exclusive coordination is unavailable, do not create, claim or transition tasks concurrently.
3. Under that coordination, search all relevant issues (including closed) and the full board before creating a bounded task. Verify membership in Project #8, including archived items, and add the existing issue only if genuinely absent. An archived item is already a member; unarchive it only when the coordinator authorizes returning it to active planning. If a create/add request has an uncertain result, reconcile by repository, title, scope and native issue number before retrying; if still uncertain, stop and ask the coordinator/owner to reconcile. If duplicates are discovered, choose one canonical issue, link the others and do not work from competing claims. To close a duplicate, set the native Duplicate status with the canonical issue ID; selecting a project column alone is not sufficient.
4. Before admitting work, read the current status, dependencies, claims and available slots. Keep at most two active tasks, including pending reservations, with at most one implementation lane by default. The coordinator records a claim/reservation comment with session/worker, scope, branch or checkout and expected evidence. Immediately before setting the native issue status to In progress, verify that the issue is open, its status still matches the expected eligible status, its project item is not archived, and its blocking dependencies are resolved. Record the count and latest ID of closure/reopening events. After the write, re-read the issue state, status, closure/reopening history, reservation and project status before granting admission. Require the issue to remain open, unchanged closure/reopening history and matching In progress statuses. If a close or reopen occurred, or any evidence is unavailable or inconsistent, stop admission even if the write appears successful; preserve the reservation until the coordinator reconciles the state with the owner. Do not silently reopen an issue or overwrite its closure decision. Todo alone is not an admission grant.
5. Before every later status transition, the coordinator reads the current issue and board state, checks the intended transition against that state and writes and verifies it serially. An intentional close or reopen requires the expected issue state and the corresponding state-transition evidence; unexpected closure or reopening requires reconciliation, not another blind status write. Do not blindly retry a delayed or uncertain mutation; freeze conflicting admissions and reconcile first. If the comment and board disagree, treat the reservation as occupied until the coordinator confirms, releases or repairs it. GitHub's independent mutations are not an atomic lock or compare-and-swap; this is a single-writer operating convention, not a distributed locking service. Built-in automations can race manual writes, and event visibility may lag. The pre/post checks are safeguards, not a guarantee against every race. If the state or event history is uncertain, do not admit the worker.

## Evidence and recovery

- Stay within the accepted scope. Record new problems separately rather than silently expanding the work or promoting parked ideas. Record blocking prerequisites as native issue dependencies and leave unadmitted blocked work in Backlog.
- Record exact revision, configuration, adapter/driver where relevant, inputs, commands, outcomes and artifacts. Distinguish current evidence, previous evidence, skips, unsupported features and fallbacks. Smoke-tested does not mean visually equivalent or production-ready.
- Use In review for review and validation. Close only when the accepted gates pass (or the owner approves a scope change). A decision or research issue can finish with a justified rejection. Update the relevant capability's Maturity and evidence only when justified; do not mark a whole milestone Done on partial results.
- Link the commit or PR. On interruption leave a handoff with branch/checkout, changes, evidence and remaining work. The coordinator reconciles unfinished reservations and apparently abandoned claims against issue comments, status, branch/worktree and known worker/session activity. Do not assume that silence or elapsed time proves inactivity. If the worker is confirmed stopped or the owner authorizes takeover, record the release/takeover and reconcile the board before granting a new claim; otherwise keep the reservation and ask the owner. Preserve existing work.
- Keep public issues free of credentials, sensitive data and private conversation links.

## Agent access

Use native issue tools or authenticated GitHub CLI on an authorized machine. The Projects scope is required for board operations. Set ISSUE_NUMBER to the actual task number; discover native IDs from the live repository. Example POSIX shell commands (adapt quoting to your shell):

```sh
gh issue view "$ISSUE_NUMBER" -R tajemniktv/TajsEngine --comments
gh api --paginate 'repos/tajemniktv/TajsEngine/issues?state=all&per_page=100' --jq '.[] | select(has("pull_request") | not) | {number,title,state}'
gh project field-list 8 --owner tajemniktv --format json
gh api graphql -H "GraphQL-Features: issue_fields" -f query='query{repository(owner:"tajemniktv",name:"TajsEngine"){issueTypes(first:50){nodes{id name}} issueFields(first:50){nodes{... on IssueFieldSingleSelect{id name options{id name}}}} planningStatuses(first:25){nodes{id name}}}}'
gh api graphql -H "GraphQL-Features: issue_fields" --paginate -f query='query($endCursor:String){user(login:"tajemniktv"){projectV2(number:8){items(first:100,after:$endCursor,archivedStates:[ARCHIVED,NOT_ARCHIVED]){totalCount pageInfo{hasNextPage endCursor} nodes{id isArchived content{... on Issue{id number url title state status{name} issueType{name} issueFieldValues(first:25){nodes{... on IssueFieldSingleSelectValue{name field{... on IssueFieldSingleSelect{id name}}}}}} ... on PullRequest{url title} ... on DraftIssue{id title}} fieldValues(first:50){nodes{... on ProjectV2ItemFieldSingleSelectValue{name field{... on ProjectV2FieldCommon{name}}} ... on ProjectV2ItemIssueFieldValue{field{... on ProjectV2FieldCommon{name}} issueFieldValue{... on IssueFieldSingleSelectValue{name}}}}}}}}}}'
```

Follow every page until hasNextPage is false and compare the unique item count with totalCount. The inventory explicitly includes both archived and unarchived members; inspect isArchived before admission or adding an item. If the inventory changes during paging, reconcile under the single-writer convention. Use the following read before and after admission to compare issue state and the count/latest ID of ClosedEvent and ReopenedEvent records. A changed count or latest event ID is a reason to stop. The full inventory above establishes project membership, archive state and project status.

```sh
gh api graphql -f query='query($number:Int!){repository(owner:"tajemniktv",name:"TajsEngine"){issue(number:$number){id number state status{id name} timelineItems(last:1,itemTypes:[CLOSED_EVENT,REOPENED_EVENT]){totalCount nodes{__typename ... on ClosedEvent{id createdAt} ... on ReopenedEvent{id createdAt}}}}}}' -F number="$ISSUE_NUMBER"
```

Only the coordinator may perform the following writes after checking membership, claim and expected state. Use actual IDs and names obtained from the live issue and repository; the shell variables below are placeholders.

```sh
# If the actual issue is absent from the full board:
gh project item-add 8 --owner tajemniktv --url "$ISSUE_URL"
# Change the authoritative issue classification:
gh issue edit "$ISSUE_NUMBER" -R tajemniktv/TajsEngine --type "$TYPE"
# Temporary project-view compatibility only:
gh project item-edit 8 --owner tajemniktv --url "$ISSUE_URL" --field "Work type" --value "$TYPE"
gh api graphql -H "GraphQL-Features: issue_fields" -f query='mutation($issue:ID!,$field:ID!,$option:ID!){setIssueFieldValue(input:{issueId:$issue,issueFields:[{fieldId:$field,singleSelectOptionId:$option}]}){issue{id number}}}' -f issue="$ISSUE_NODE_ID" -f field="$FIELD_NODE_ID" -f option="$OPTION_NODE_ID"
# Optional: if you maintain a classification label, remove the obsolete one when reclassifying.
# gh issue edit "$ISSUE_NUMBER" -R tajemniktv/TajsEngine --remove-label "$OLD_LABEL"
# For admission only, use the discovered In progress status ID after the checks above.
# Other intentional transitions require their own expected state; Duplicate uses the separate example below.
gh api graphql -f query='mutation($issue:ID!,$status:ID!){setIssueStatus(input:{issueId:$issue,statusId:$status}){issue{id status{name}}}}' -f issue="$ISSUE_NODE_ID" -f status="$STATUS_NODE_ID"
```

For an intentional duplicate closure, identify the canonical issue by its actual node ID and discover the Duplicate status ID. Check that the canonical issue is distinct and represents the same work, then use the dedicated native mutation (not the admission example):

```sh
gh api graphql -f query='mutation($issue:ID!,$status:ID!,$canonical:ID!){setIssueStatus(input:{issueId:$issue,statusId:$status,duplicateIssueId:$canonical}){issue{id state status{name}}}}' -f issue="$ISSUE_NODE_ID" -f status="$DUPLICATE_STATUS_NODE_ID" -f canonical="$CANONICAL_ISSUE_NODE_ID"
```

Verify the closed issue, its Duplicate status and canonical relationship in its timeline or UI. Reconcile project status if necessary; do not use a project field change alone to mark a duplicate.

Read back every write, including native Type and its temporary Work type mirror, the native issue fields and their linked project values when reclassifying, and both issue and project status after a transition. Sync with issue status is enabled for Project #8; if values diverge, reconcile them explicitly before admitting work. Do not use a closing status without intending to close the issue. Never guess IDs or store credentials. If board access is unavailable, report the gap and continue only read-only work or separately owner-approved, demonstrably non-overlapping work.

For repository-level daily work, use `is:issue is:open -type:Capability -type:Milestone`; the full Overview intentionally includes them. On the project, use Work type, linked native fields and status; retire the compatibility field after native type filtering reliably covers the complete inventory.
