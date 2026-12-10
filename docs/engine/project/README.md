# Project

[Engine](../README.md)

[Project](../../../engine/project/) owns the native project descriptor, document
identity, authoring sessions and publication. Editor views and file-based
commands use shared Project services. [World](../world/README.md) owns the meaning
of authored entities and link overrides. [Assets](../assets/README.md) supplies
records and payloads; Foundation supplies file primitives.

- [Opening, saving, and recovery](open-save-recovery.md)
- [Project render settings reference](../../reference/project-render-settings.md):
  Project owns persistence and migration; Renderer owns interpretation.
