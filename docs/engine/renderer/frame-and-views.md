# Frame and view contract

[Renderer](README.md)

The frame plan selects effective providers for the requested image product and
declares their inputs and outputs. A fallback or unavailable product is explicit.
Scene-linear radiance and display output are distinct products; display exposure
and denoising must not silently change a raw linear export.

A view owns its targets and temporal state; shared immutable geometry and
textures live with device resources. Renderer owns the preview texture and
keeps submitted references alive through resize. Hosts re-query after resize,
and UI-only presentation can reuse a completed scene image without advancing
scene history. Offscreen capture renders a finite workload and is not a
generated presentation frame.

[Current frame implementation](../../reference/implementation-notes.md#the-editor-frame)
