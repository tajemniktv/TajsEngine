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
Terrain regions use separate mesh assets and durable placement identities.
A grid shares dimensions, border samples and normal stencils. Region cells
select the active terrain, child props and foliage for rendering and picking.
Static collision uses the same World policy. Global weather and water remain
future scope.

The Level Environment owns the civil clock and finite-segment atmosphere
controls. An environment texture asset owns the procedural sky recipe. Each
published sky pairs the evaluated world-space celestial state with the HDR
product generated for it, including during interactive coalescing.

The generated HDR supplies diffuse and indirect environment light, including
clouds and twilight. The renderer adds visible discs and stars to primary
camera sky radiance. Directional lights supply direct solar and lunar energy
to surfaces and the corresponding shadow paths. Low fog and aerial
perspective are Level Environment controls evaluated on the camera segment in
scene-linear space. Their optical depths add before evaluating the shared
transmittance. Distant sky samples already include the distant atmosphere.

[Terrain and sky guide](../../guides/terrain-and-sky.md)
