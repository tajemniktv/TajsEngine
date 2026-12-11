# Renderer

[Engine](../README.md)

[Renderer](../../../engine/renderer/) evaluates an immutable World snapshot and
a view. It owns pass selection, resource intent, render histories, and image
products. Graphics owns the underlying GPU resources and submission. A viewport
or capture host supplies view settings and consumes products through the shared
renderer rather than implementing a second set of shading rules.

An opaque metallic-roughness surface can carry up to two ordered masked overlays.
The shared material evaluator applies each linear red-channel weight in order and blends
linear base color, perceptual roughness, metallic, and shading normals.
The mask, metallic-roughness map, and normal map are interpreted in linear color space.
Raster and ray paths retain the base material's coverage, emission, and optical
boundary properties. Terrain paint publishes these overlays through the ordinary
mesh material snapshot. A separate linear modifier map multiplies final base
color and adds a signed roughness offset after overlay composition.

- [Frame and view contract](frame-and-views.md)
- [Techniques and shared data](techniques.md)
