# Renderer

[Engine](../README.md)

[Renderer](../../../engine/renderer/) evaluates an immutable World snapshot and
a view. It owns pass selection, resource intent, render histories, and image
products. Graphics owns the underlying GPU resources and submission. A viewport
or capture host supplies view settings and consumes products through the shared
renderer rather than implementing a second set of shading rules.

- [Frame and view contract](frame-and-views.md)
- [Techniques and shared data](techniques.md)
