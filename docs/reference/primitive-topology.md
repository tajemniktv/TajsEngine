# Native point and line geometry

Native meshes store indexed point, line, or triangle topology. glTF `POINTS` and
`LINES` keep their source index streams; `LINE_STRIP` and `LINE_LOOP` expand into
indexed line segments, including the loop's closing segment. Triangle strips
and fans continue to expand into triangles. Points and lines retain their
authored vertices, colors, UVs, normals, tangents and deformation streams.
Native geometry version 3 persists topology and the source lighting policy;
versions 1 and 2 reopen as triangles.

## Raster and material behavior

Point and line pipeline variants use D3D12 point-list and line-list topology.
They have one-pixel coverage at the scene rendering resolution. Upscaling, when
enabled, reconstructs that rendered image along with the rest of the scene.
The importer does not turn these primitives into triangles, tubes, or spheres.

The [glTF point/line material conventions](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#point-and-line-materials)
are retained per mesh, without rewriting a material shared with a triangle:

| Authored streams | Effective shading |
| --- | --- |
| Normal and tangent | Standard material, including normal maps |
| Normal, no tangent | Standard material with normal and coat-normal maps disabled |
| No normal | Vertex-modulated base color plus authored emission |

An explicitly unlit glTF material keeps its base-color-only extension behavior.
Triangle back-face culling does not remove points or lines. Alpha masks and
ordered transparent/refraction composition retain the existing native material
rules.

## Visibility and transport

Direct rasterization writes the normal, depth, material, motion, and durable
entity-ID products for every supported topology. The triangle visibility atlas
continues to contain only triangles. In a visibility-buffer frame, a real
point/line raster pass follows triangle resolution and depth-tests against the
triangle result. Software primary visibility uses the same point/line pass
after tracing triangle camera visibility.

Path transport uses these raster primary guides whenever the scene contains
points or lines. A request for independent path-reference camera rays reports
the raster-primary fallback explicitly. Secondary rays and shadow maps exclude
zero-area primitives: they have no authored world-space thickness. A finite
surface, such as a modeled tube, is required when that physical area matters.
Sparse ray instance rows preserve material, advanced-material, and temporal
history correspondence while omitting point/line TLAS leaves.

Viewport selection evaluates points and line segments in viewport space,
retaining depth and alpha coverage. Lines crossing a clip plane are clipped
before perspective-correct interpolation. They do not acquire a world-space
collision radius. Native welding and deformation preserve the topology and
lighting policy.

## Verification

`tests/gltf_import.cpp` covers indexed points, lines, line strips and line loops.
`tests/primitive_topology.cpp` covers native bulk roundtrip, welding, sparse ray
row identities, GPU depth/entity IDs, material output and motion across direct
raster, visibility-buffer and software-primary modes, plus path-primary policy.
`tests/viewport_picking.cpp` covers point/line selection with alpha, depth, and
one-pixel line coverage. `tests/frame_plan.cpp` checks the explicit provider
fallback and its frame-product dependencies.
