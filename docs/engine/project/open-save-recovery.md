# Project opening, saving, and recovery

[Project](README.md)

## Current contract

- A project descriptor defines mounted roots and the startup Scene identity.
  The editor opens the configured Scene when it exists. A missing startup
  reference leaves the project open so another saved Scene can be selected.
  CLI and capture operations that request a missing Scene fail.
- A document key is its kind and persistent ID, not its tab, window, or filename.
  `ProjectAuthoringSession` owns drafts, saved baselines, and transaction
  history. Editor and file-based commands use the same domain operations.
- Save Document publishes the selected document and necessary dependencies.
  Save All publishes the dirty set. Both use a shared revision-checked
  publication path. The project validates affected references against the
  resulting records; the platform journal handles interrupted file writes.
  The first project save publishes the current draft and asset catalog from
  the existing authoring session. It retains document identity and history.
- Legacy readers preserve the on-disk files during open. The explicit Scene
  upgrade replaces the legacy documents and updates the startup reference in
  one project transaction. A file or identity collision aborts the upgrade.
- Native project bulk is authoritative. Derived asset caches are regenerable
  and do not become an alternative source of authored state.
