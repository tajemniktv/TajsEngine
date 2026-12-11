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

Editor and CLI captures use the same finite refinement policy. Path transport
must make progress to the exact samples-per-pixel target. Captures wait for
applicable diffuse probes and temporal history to settle, with a bounded
refinement frame count. A host checks convergence after each frame completes.
For asynchronous capture, the graphics submission keeps the renderer and its
view resources alive until the fence completes. The host can abandon the
export without waiting for the queue.

The frame plan also determines which pipeline recipes are needed. Interactive
views poll preparation on a worker shared by the device's render resources.
Only the render thread publishes completed pipelines to a view. Changing the
requested product cancels obsolete queued work, and replacing a view releases
its requests without joining the worker. A driver call already in progress may
finish after cancellation. Converged viewport exports poll the same worker.
CLI captures and scripted interactive viewport frames can prepare required
recipes synchronously for deterministic output.

[Current frame implementation](../../reference/implementation-notes.md#the-editor-frame)
