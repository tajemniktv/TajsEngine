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

Painted foliage belongs to the Level. It uses ordinary mesh geometry and
materials, with placement heights evaluated against the current terrain.
Terrain streaming, broader atmosphere and weather interactions, and water
are future scope.

[Terrain and sky guide](../../guides/terrain-and-sky.md)
