# Terrain and sky authoring

Terrain and procedural sky are editable native asset recipes. Their generated
products use the existing Static Mesh and Environment Texture paths, so the
editor, renderer and saved Level agree on one asset identity.

## Terrain workflow

Use **Add → Terrain** in the hierarchy to create a terrain asset and place it in
one undoable transaction. Use **New terrain** in the Content browser to create
the asset independently, then drag it into a Level. Every placement of the same
asset shares its heightfield, mesh, default material and collision settings.

Open the terrain asset to set sample counts, width, depth, height scale and
texture tile size. Resizing the sample grid bilinearly resamples existing
heights. Width and depth change the horizontal extent; height scale converts
stored dimensionless samples to meters. The mesh is centered on its local XZ
origin. Positive heights extend along local +Y.

**Import heightmap** reads PNG, TIFF, PFM, OpenEXR, Radiance HDR and ordinary image
formats. The image is numeric height data: no sRGB transfer function is applied.
Native 16-bit PNG/TIFF and floating-point PFM/EXR/HDR/TIFF precision is retained.
RGB input is converted using Rec.709 luminance weights. PFM and EXR heights can be
negative. Top image rows map to the terrain's negative-Z edge. Import resamples
into the authored grid and stores the resulting samples inside the native
asset; reopening the project does not require the original image file.

The asset inspector provides **Raise**, **Lower**, **Smooth** and **Flatten**.
Choose a mode and radius, then click the heightfield map or enter an exact local
center and press **Apply brush**. Each click is one undoable stroke. Stroke height
is measured in meters. Smooth reads the previous field for all affected samples,
so traversal order cannot bias its result. Flatten approaches the authored target
height. Both use the stroke height as their maximum height change. **Clear
heights** returns to an exactly flat field and is also undoable.

Generated UV0 tiles once per authored texture tile size. UV1 spans [0,1] over the
whole terrain. Normals use heightfield derivatives and tangents follow increasing
local X with the correct handedness for increasing local Z. The material slot is
the ordinary `surface` slot, initially assigned to the project's Default Surface.
Terrain uses ordinary indexed geometry in raster, VisBuffer, ray visibility,
path transport, picking, shadows and mesh-triangle collision queries.

This implementation is a single editable heightfield, with 2–1025 samples per
axis. It does not implement streamed terrain tiles, clipmap LOD, erosion,
multi-layer terrain paint, continuous 3D brush dragging or foliage placement.
Large grids therefore have the same geometry/ray-acceleration costs as another
mesh with that triangle count.

## Sky workflow

Use **New sky** in the Content browser, then assign it to the Level's Environment
component using the existing environment asset action. The asset inspector
exposes air density, aerosol density and directionality, observer altitude,
ground RGB albedo and bake resolution. Preview images use a neutral default sun;
the Level's generated image uses its active directional sun, including intensity
and color. Changing the sun or recipe regenerates the cached HDR environment.

Reusable Compositions have no active-sun selector, so their procedural sky uses
the first visible directional light in document order, including inherited
visibility. That light still contributes direct illumination exactly once.
An explicitly zero-intensity first sun produces a dark atmosphere; hiding it
selects the next visible directional light. With no visible directional light,
the Composition's atmosphere is dark.

The CPU baker integrates RGB single scattering through exponential Rayleigh and
Mie density profiles above spherical ground. It accounts for atmospheric
attenuation on view and sun segments, ground shadowing and direct Lambertian
ground reflection. It does not model multiple scattering, ozone absorption,
spectral dispersion, clouds, stars or terrain's shadow on the atmosphere.

The direct solar disc is deliberately excluded from the environment texture.
The directional light owns direct sun illumination; putting the same source in
the HDR environment would also inject it through environment transport. The
active sun is transformed into the same environment coordinates used by the
renderer, so its forward-scattering lobe remains aligned when the environment's
orientation or yaw changes. Rotating an environment can still rotate its horizon.

The generated HDR is shared by ordinary raster ambient lighting, environment
preview and path transport. Environment strength continues to scale that image.
No second sky-specific lighting component is introduced.

The atmospheric geometry and Beer–Lambert/single-scattering formulation follow
the public equations documented in [Bruneton's atmosphere functions](https://ebruneton.github.io/precomputed_atmospheric_scattering/atmosphere/functions.glsl.html).
The implementation here is direct numerical quadrature, not that implementation's
precomputed multiple-scattering model.

## Persistence and validation

`StaticMeshAsset::terrain` and `EnvironmentTextureAsset::sky` are optional and
backward compatible. Native assets retain both recipe metadata and their normal
mesh/HDR product. Terrain samples use a hashed little-endian float32 bulk file;
an empty field is represented explicitly as flat. The recipe is authoritative,
and native load regenerates the product so it cannot silently disagree with
editable controls. Immutable asset replacement provides the existing project
transaction, undo/redo, save, duplicate, rename and reference behavior.

`assets.procedural_geometry` verifies analytic plane normals/tangents, grid
resampling, brush symmetry and rollback, image value semantics, and sky
radiometric invariants. `assets.procedural_authoring` checks actual 16-bit PNG
and signed PFM decoding, shared placements, source-file independence,
immutable publication, active-sun changes, undo/redo and native save/reopen.
`renderer.visibility_pipeline` includes generated terrain across direct raster,
VisBuffer, software primary and path primary modes. `renderer.deformation_motion`
separately verifies exact prior-pose motion across all three camera providers.
