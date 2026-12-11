# Renderer

[Engine](../README.md)

[Renderer](../../../engine/renderer/) evaluates an immutable World snapshot and
a view. It owns pass selection, resource intent, render histories, and image
products. Graphics owns the underlying GPU resources and submission. A viewport
or capture host supplies view settings and consumes products through the shared
renderer rather than implementing a second set of shading rules.

An opaque metallic-roughness surface can carry one ordered masked overlay.
The shared material evaluator reads its linear red-channel weight and blends
linear base color, perceptual roughness, metallic, and shading normals.
The mask, metallic-roughness map, and normal map are interpreted in linear color space.
Raster and ray paths retain the base material's coverage, emission, and optical
boundary properties. Terrain paint publishes this overlay through the ordinary
mesh material snapshot.

- [Frame and view contract](frame-and-views.md)
- [Techniques and shared data](techniques.md)
