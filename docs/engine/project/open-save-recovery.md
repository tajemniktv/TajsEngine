# Project opening, saving, and recovery

[Project](README.md)

## Current contract

- A project descriptor defines mounted roots and the startup Level identity.
  The editor opens the configured Level when it exists. If it is missing, the
  project opens without a Level and displays a warning. A project can publish
  other Levels while the startup reference is unresolved. The user can set
  a saved Level as startup from Content. CLI and capture operations that
  request a missing Level fail.
- A document key is its kind and persistent ID, not its tab, window, or filename.
  `ProjectAuthoringSession` owns drafts, saved baselines, and transaction
  history. Editor and file-based commands use the same domain operations.
- Save Document publishes the selected document and necessary dependencies.
  Save All publishes the dirty set. Both use a shared revision-checked
  publication path. The project validates affected references against the
  resulting records; the platform journal handles interrupted file writes.
  The first project save publishes the Untitled Level and its asset catalog
  from the existing authoring session. This updates its saved baselines and
  retains document identity and Undo and Redo history.
- Native project bulk is authoritative. Derived asset caches are regenerable
  and do not become an alternative source of authored state.
