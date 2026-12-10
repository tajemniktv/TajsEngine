# Assets

[Engine](../README.md)

[Assets](../../../engine/assets/) owns typed content identities, dependency
records, native codecs and payload lifetimes. Import converts external source
data into native records; supported source formats do not define native
runtime contracts. Reimport resolves source identity and authored edits
rather than treating every source change as a new asset.

Project coordinates publication of native records and immutable bulk.
Derived products such as prepared textures can be regenerated; native bulk
cannot be replaced by a derived cache. Renderer consumes asset handles and
evaluates materials, while Editor owns how assets are presented and edited.
Asset streaming concerns payloads, not World entity activation or GPU residency.

[Source format reference](../../reference/asset-import-formats.md) ·
[Asset authoring guide](../../guides/asset-authoring.md)
