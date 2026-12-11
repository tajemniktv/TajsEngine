# TajsUI

[Engine](../README.md)

[TajsUI](../../../engine/ui/) owns retained controls, layout and styling, focus,
input dispatch and semantic interaction. The consumer supplies command meaning,
domain data, and the window/document policy. A control exposes its semantics
without needing to know which Editor action consumes them.

Windows accessibility and presentation are adapters. D3D12 composition supports
the editor and Gallery. Software composition presents text and shapes in the
project launcher and startup window without a graphics device. Reusable UI behavior
does not belong in Editor, and authoring rules do not belong in generic
controls.

[Widget and automation reference](../../reference/tajs-ui.md)
