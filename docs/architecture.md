# TajsEngine architecture

[Documentation home](README.md)

TajsEngine is a Windows x64, D3D12-focused engine. The authoring Editor,
command-line modes, and offscreen capture compose shared engine services.
`Tajs::Engine` is the shared engine library; `Tajs::ECS` is independently
buildable and does not depend on the Windows host. Source dependencies are
checked by [CMake](../cmake/CheckEngineBoundary.cmake).

## Systems

- [Engine](engine/README.md): Foundation, Project, World, Assets, Graphics,
  Renderer, Environment, TajsUI, and Runtime & Simulation.
- [Editor](editor/README.md): authoring commands, workspace, document views, and
  interactive viewports.
- [Application](application/README.md): process entry, host modes, and service
  composition. It is not a second engine or a gameplay runtime.
- [Engineering](engineering/README.md): build, tools, diagnostics, and validation
  infrastructure. Procedures and results live outside the architecture.

## Boundaries

1. **Authored state.** Scene and entity graph define authored Scenes, entities,
   links and overrides. Assets indexes content identities and payloads.
   Project coordinates drafts and publishes durable changes. Editor is a
   client of those services.
2. **Rendering.** Scene publication extracts evaluated data. The host supplies a view.
   Renderer selects passes and publishes image products; Graphics owns native
   resources, submissions, fences, and presentation primitives. Renderer does
   not write changes back to the authored world.
3. **Authoring versus Play:** the same ECS model can underpin both. The intended
   Play boundary is a separate live simulation lifetime; runtime changes do not
   become authoring changes unless explicitly applied.
4. **UI versus host:** TajsUI owns reusable controls and semantics. Editor
   chooses the actions and document targets; platform and graphics adapters own
   native windows and GPU work.

## Source layout and documentation

The system pages link to the current source owners. A system can span several
source directories, and a future system does not need a matching CMake target.
Use the system or subsystem name for the primary GitHub **Area** when it fits;
an Area routes work and is not a code dependency. Keep prospective design
explicitly marked instead of presenting it as current behavior.
