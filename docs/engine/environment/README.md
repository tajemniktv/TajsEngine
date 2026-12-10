# Environment

[Engine](../README.md)

Current terrain and sky capabilities span existing systems. Terrain recipes
belong to native mesh assets; sky recipes belong to environment texture assets.
World entities reference them through ordinary components. Renderer evaluates
the visual representation; neither generation nor rendering becomes the owner
of placed World entities. The Editor supplies authoring controls.

Terrain cutouts are authored topology at cell resolution. Fully cut chunks
retain their native section ordinals for editing and persistence. Extraction
omits their empty geometry. Cutout boundaries retain fine triangles for raster,
ray visibility, picking, and mesh-triangle collision.

Terrain streaming, broader atmosphere/weather interactions, vegetation, and
water are future scope. This boundary does not require a separate source
module today.

[Terrain and sky guide](../../guides/terrain-and-sky.md)
