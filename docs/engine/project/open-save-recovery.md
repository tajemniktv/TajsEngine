# Project opening, saving, and recovery

[Project](README.md)

## Current contract

- A project descriptor defines mounted roots and the startup Level identity.
  Opening a project resolves that identity; authoring a saved Level directly
  is distinct from selecting a startup Level.
- A document key is its kind and persistent ID, not its tab, window, or filename.
  `ProjectAuthoringSession` owns drafts, saved baselines, and transaction
  history. Editor and file-based commands use the same domain operations.
- Save Document publishes the selected document and necessary dependencies.
  Save All publishes the dirty set. Both use a shared revision-checked
  publication path. The project validates affected references against the
  resulting records; the platform journal handles interrupted file writes.
- Native project bulk is authoritative. Derived asset caches are regenerable
  and do not become an alternative source of authored state.

## Intended recovery behavior

A missing startup Level currently blocks opening the project in Editor.
[#214](https://github.com/tajemniktv/TajsEngine/issues/214) tracks a recovery
path: Editor should surface the warning without rewriting the descriptor or
silently choosing a new Level. If no saved Level remains, the user needs an
explicit way to save a replacement and select it as startup in the same checked
transaction. An explicitly requested missing Level in CLI/capture stays an error.
This is a proposed contract, not an implemented workflow.
