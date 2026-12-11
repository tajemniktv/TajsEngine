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
Terrain streaming, global weather simulation and water remain future scope.

The active Level Environment can own a civil clock. Scene extraction resolves
its world-space celestial directions once for each published state. The clock
can drive the selected atmosphere sun and contributes a dedicated moon light.
The procedural sky asset owns the atmospheric and cloud recipe. Interactive
extraction can coalesce clock requests behind the previous compatible sky
publication, which pairs the HDR product with its original celestial state.
Offline and capture hosts can extract the exact authored sample synchronously.

The generated HDR supplies diffuse and indirect environment light, including
clouds and twilight. The renderer adds visible discs and stars to primary
camera sky radiance. Directional lights supply direct solar and lunar energy
to surfaces and the corresponding shadow paths. Low fog and aerial
perspective are Level Environment controls evaluated on the camera segment in
scene-linear space. Their optical depths add before evaluating the shared
transmittance. Distant sky samples already include the distant atmosphere.

[Terrain and sky guide](../../guides/terrain-and-sky.md)
