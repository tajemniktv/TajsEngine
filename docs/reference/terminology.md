# Terminology

[Documentation home](../README.md)

- **Entity:** an object in a World with data supplied by components.
- **Level:** an authored place and the graph saved for it.
- **Composition:** a reusable authored graph, which a Level can place as a linked instance.
- **Authored ID / ECS handle:** persistent identity in serialized content versus a transient handle in one ECS world.
- **Document / view / window:** editable authored state, its interactive presentation, and the native host for that presentation.
- **World snapshot:** evaluated, immutable data passed to Renderer; not an editable document.
- **Derived data:** regenerable output, unlike authoritative project records and native bulk.

See [World](../engine/world/README.md) and [Editor](../editor/README.md) for the corresponding contracts.
