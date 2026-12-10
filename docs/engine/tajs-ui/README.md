# TajsUI

[Engine](../README.md)

[TajsUI](../../../engine/ui/) owns retained controls, layout and styling, focus,
input dispatch and semantic interaction. The consumer supplies command meaning,
domain data, and the window/document policy. A control exposes its semantics
without needing to know which Editor action consumes them.

Windows accessibility and D3D12 composition are adapters. Reusable UI behavior
does not belong in Editor, and authoring rules do not belong in generic
controls.

[Widget and automation reference](../../reference/tajs-ui.md)
