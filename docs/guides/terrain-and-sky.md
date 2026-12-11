# Terrain and sky authoring

Terrain and procedural sky are editable native asset recipes. Their generated
products use the existing Static Mesh and Environment Texture paths, so the
editor, renderer and saved Level agree on one asset identity.

## Walk the Hillside sample

Open [Hillside.tproject](../../projects/Hillside/Hillside.tproject). Its active
camera faces the cave from the trail. Click **Walk**, use **WASD** and hold
the right mouse button to look around. Follow the trail forward to walk from
the heightfield onto the separate stone floor. The far end of the passage is
under intact terrain. Press **Escape** to return to editing.

## Terrain workflow

Use **Add → Terrain** in the hierarchy to create a terrain asset and place it in
one undoable transaction. Use **New terrain** in the Content browser to create
the asset independently, then drag it into a Level. Every placement of the same
asset shares its heightfield, mesh, default material and collision settings.

Open the terrain asset to set sample counts, width, depth, height scale,
texture tile size, chunk size and LOD error. Resizing the sample grid bilinearly resamples existing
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

**Export heightmap** writes the authored samples as a single-channel float32
OpenEXR image without normalizing the range. Use the same sample counts and
height scale on import for an exact height round trip. The EXR contains heights
only. Keep the native terrain asset to preserve width, depth, cutouts, and
materials.

**Bake static mesh** creates a separate native Static Mesh asset from the
terrain's fine geometry, including its cutouts, material slot, and collision
mode. Use it when the terrain shape is ready to reuse as ordinary mesh content.
The baked asset is independent of later sculpting.

The asset inspector provides **Raise**, **Lower**, **Smooth** and **Flatten**.
Choose a mode and radius, then drag the heightfield map. The map previews the
whole stroke while the pointer is captured, including movement outside its
bounds. Releasing applies one native edit and one Undo step; Escape or lost
capture cancels the preview. The 3D mesh updates on release. An edit to the
underlying terrain during a gesture rejects the stale stroke instead of
overwriting the newer source. Enter an exact local center and press **Apply
brush** for a single dab.

Select a placed terrain in a Level and enable **Sculpt** in the viewport. The
ring shows the brush footprint on the terrain. Drag with the left button for a
live 3D preview, then release to apply the stroke to the shared asset. Move
off the surface and back to leave a gap in the stroke. Escape and lost capture
discard the preview. Select a transform tool or toggle **Sculpt** off to resume
ordinary selection and transforms.

Hold Shift when starting a stroke to Smooth, or Control to swap Raise and
Lower. In Flatten mode, Control-click the terrain to sample its local height.
Picking uses the visible placement's fine authored triangles throughout the
gesture. The preview affects every placement of the asset in that viewport.
Undo and Redo change the shared heightfield in one step. Save the project to
keep the stroke when reopening the Level.

Use **Slope** to grade a straight run between heights. Press at the starting
height, drag to the ending height, and release to commit. The brush radius
sets the width of the graded run. Height per dab controls how quickly the
terrain approaches the slope.

Use **Cut** to open holes for cave meshes, entrances or trenches. **Fill**
restores the original height surface through a cutout. Control temporarily swaps
Cut and Fill. The brush acts on the cells it overlaps and keeps their height
samples. Terrain with cut cells keeps full detail in the affected chunks so the
same opening reaches picking, raster, rays and mesh-triangle collision.
When changing the grid resolution, the new cell centers sample the old cutout
map. For a completely cut terrain, select it in the Outliner before filling.

Choose up to two paint materials in the terrain asset inspector and select a layer.
Select **Paint** and the layer in the Level viewport, then drag to apply it.
Control-drag erases paint. Swap layer order in the asset inspector. Later layers
blend over earlier layers. Enable slope blend on a layer and set start and end
angles to derive its weight from terrain slope. Painting and erasing create
local overrides without modifying the automatic slope settings. Select **Tint**
or **Roughness** in the paint toolbar to paint those channels independently of
material weights. Tint multiplies the linear surface color; roughness is a
signed offset. Control-drag restores the selected channel to neutral.
The shared mask blends base color, roughness, metallic, and shading normals.
The original surface still owns coverage and optical boundary settings.
Paint is shared by every placement of the terrain, with the same preview,
Undo, and save behavior as sculpting. The mask keeps its original resolution
when you resample heights. Baked meshes retain the paint and its material.
Use **Import weights** in the terrain asset to replace the paint with a
grayscale image. Black selects the base material and white selects the paint
material. The input resamples to the existing paint grid and the change is
undoable. **Export weights** writes the linear values to a single-channel
OpenEXR image. With slope blending enabled, weight exchange uses the manual
weight map; importing makes it a full-surface override of the automatic blend.

For sculpting and material painting, use **Round brush** to choose a project
texture as the brush shape. The texture's luminance and alpha scale the dab
inside its radius. Its top edge points toward local negative Z. Pick **Round
brush** again from the menu to restore the default shape. The current brush
choice belongs to the editor view, and saved strokes keep their results after
the texture is changed or removed.

Use **Foliage** to choose a Static Mesh and paint instances on the selected
terrain. Spacing sets the distance between candidate positions. A given
placement, mesh, and spacing reproduces the same positions and variations
when you repaint an area. Control-drag removes instances of that mesh within
the brush. Foliage belongs to the Level, so two placements of the same terrain
can have different vegetation. Instances follow the terrain's height and
disappear over cutouts until you fill them. Foliage uses shared mesh geometry
for rendering, shadows and rays. The Level supports up to 16,384 instances.

Radius and **Height per dab** use terrain-local meters. Dabs are spaced at one
quarter of the radius along the pointer polyline, with both endpoints included,
so extra pointer events on the same path do not change the result. Smooth reads
the previous field for all samples of each dab, so traversal order cannot bias
its result. Flatten approaches the authored target height. Both modes use
Height per dab as their maximum height change before falloff. **Clear heights**
returns to an exactly flat field and is also undoable. Invalid or excessively
large strokes leave the source unchanged.

Generated UV0 tiles once per authored texture tile size. UV1 spans [0,1] over the
whole terrain. Normals use heightfield derivatives and tangents follow increasing
local X with the correct handedness for increasing local Z. The material slot is
the ordinary `surface` slot, initially assigned to the project's Default Surface.
Terrain uses ordinary indexed geometry in raster, VisBuffer, ray visibility,
path transport, picking, shadows and shared mesh-triangle collision geometry.

### Regions and props

Set the terrain dimensions first. Select its Scene placement, open the Static
Mesh component and choose **Add region**. Enter an X, Z offset in whole cells.
For example, `1, 0` adds a neighbor to the right and `0, -3` leaves a gap.
The first addition creates a common parent that retains the original placement.
Transform the parent to move, rotate or scale the landscape as a unit.
Each region must fit the 32 MiB geometry budget. A 513 × 513 heightfield
with 64 cells per chunk fits. Reduce the sample count before adding larger
meshes to a grid.
Use **Move region** for a relative grid move and delete the selected entity
to remove its region. The underlying mesh asset remains in Content.

Each region has its own asset. Open it for signed EXR exchange or baking.
Adjacent regions share border samples and one extra row for shading normals.
Import changes the selected region and matching borders. New and moved
regions inherit existing borders. Height resolution, material order and slope
settings apply across the grid. Sculpt, paint and scatter foliage across
neighbors with one stroke. Undo restores the whole operation.

To make a prop follow height changes, place its origin above a solid terrain
cell. In its Static Mesh component, choose **Anchor to terrain** and select
the placement. The prop becomes a child of that region and keeps its vertical
offset in terrain-local metres. Over a cutout the prop uses its original local
pose until the surface returns. **Detach from terrain** keeps the displayed
world pose. Deleting the terrain promotes the prop with its authored pose.
Foliage instead disappears over cutouts.

### Navigation

**Nav…** sets the lower and upper XYZ limits of the bake, cell size, agent
height, radius, step and maximum slope. Enter world metres and degrees.
The grid accepts up to 256 columns on each axis. Turn on shared triangle
collision for the terrain and cave. Separate floor and roof triangles allow
walkable ground at more than one height. Select an obstacle and click
**Exclude** to remove its bounds from navigation. **Clear** removes exclusions.
Exclusions limit routing, while physical walls require colliders.

**Bake** refreshes the saved navigation samples. Save the Scene to persist
them. After changing collision or heights, **Walk** checks the inputs and
refreshes stale navigation in the walking session. Use **Bake** again before
saving to replace the stored version. Walk starts at the current viewport
camera, with feet 90% of the agent height below the eye.

### Chunks and camera LOD

The source remains one editable heightfield with 2–1025 samples per axis. It is
divided into deterministic row-major chunks. **Chunk cells** is a power of two
from 8 to 1024; the default is 64. Partial outer chunks preserve arbitrary valid
sample counts. Edits regenerate only chunks whose heights or one-sample normal
halo changed. Unchanged chunks reuse their immutable fine and coarse products.

Each coarser mesh retains every sample along its outer boundary. Adjacent chunks
can therefore select different levels while sharing exactly the same boundary
segments, normals and UVs. There are no skirts or extra collision walls. The
interior is simplified with a conservative vertical error measured against the
authored piecewise-planar triangle surface, including crossed triangle edges.

**LOD error (px)** selects the coarsest level whose bound fits the current
display-pixel budget. The default is two pixels; zero explicitly keeps full
geometry. Projection includes the actual camera, viewport dimensions and
affine placement, including nonuniform scale, shear and the perspective depth
term. This is a geometric displacement bound, not a bound on changes to shading,
reflections or shadow images. Terrain intersecting the near plane conservatively
retains fine geometry unless its geometric error is exactly zero.

The renderer publishes the selected mesh through the ordinary scene-resource
transaction before recording a frame. Camera depth, native visibility geometry,
lighting, shadows and ray acceleration consequently use the same topology.
Changing topology invalidates previous-vertex motion correspondence and affected
render histories. The live asset preview also selects from its current orbit
camera and viewport extent. Picking and mesh-triangle collision always retain
the authored fine meshes. Independent **Path Reference** explicitly restores
full geometry; ordinary path transport follows the live LOD policy.

The live view and physics select nearby World cells under a 32 MiB budget
for fine terrain vertices and indices. The budget excludes the CPU authoring
catalog, textures, foliage, props and acceleration structures. All source
samples and derived chunk levels remain in the catalog. Cell and LOD changes
can rebuild GPU geometry and ray acceleration. There is no geomorphing or
hysteresis. Terrain supports two painted overlays. Erosion and foliage wind
remain future work.

## Sky workflow

Use **New sky** in the Content browser, then assign it to the Level's Environment
component using the environment asset action. Select that Environment in the
Level and enable **Sky clock**. Drag **Hour** to scrub or enter a local civil
hour directly. Set the Gregorian date, latitude, longitude and UTC offset
together. Longitude is positive east and world +Z points north. The step
buttons move five minutes, including across midnight. Enable playback to
advance the same clock at the chosen minutes per second. Playback previews time
from the authored starting point. Pausing captures the displayed date and hour
as an edit, so the same view opens again after saving. Playback stops at the
end of 2100 and preserves its authored starting point. **Use final clock time**
saves the displayed endpoint as a paused clock edit. The sun and moon use
approximate ephemerides for scene authoring. [Solar coordinates](https://aa.usno.navy.mil/faq/sun_approx) ·
[Lunar orbital elements](https://stjarnhimlen.se/comp/ppcomp.html)

When a clock controls the active procedural sky, it drives the effective sun
and moon directions and illuminance, their shadows, and the HDR environment.
The selected atmosphere sun supplies the authored directional light identity
and shadow setting. The clock supplies its own sun when no light is selected.
Other directional lights retain their authored values. Turn off the clock to
continue using the selected atmosphere sun directly.

The asset inspector exposes air density, aerosol density and directionality,
ozone density, observer altitude, ground albedo and bake resolution. The cloud
controls set coverage, altitude in meters and drift in meters per second. Use
coverage 0 for clear sky, around 0.5 for broken clouds and 1 for overcast. The
layer changes both the background and the HDR used to light objects. Its drift
follows the authored clock across midnight. **Star intensity** adjusts the
visible stars without rebuilding the HDR. **Night exposure (EV)** adjusts
stars, airglow and the night HDR over twilight. A sky asset preview uses a
fixed daytime sample.

Reusable Compositions have no active-sun selector, so their procedural sky uses
the first visible directional light in document order, including inherited
visibility. That light still contributes direct illumination exactly once.
An explicitly zero-intensity first sun produces a dark atmosphere; hiding it
selects the next visible directional light. With no visible directional light,
the Composition's atmosphere is dark.

The CPU baker integrates RGB Rayleigh and Mie scattering above spherical ground.
Ozone adds wavelength-dependent absorption through a tent-shaped density profile
between 10 and 40 km, peaking at 25 km. A density of one uses absorption
coefficients `(0.650, 1.881, 0.085) × 10⁻⁶ m⁻¹` at the peak. Ozone contributes
no scattering. All three constituents attenuate both view and sun segments.
Ground blocks sunlight and contributes direct Lambertian reflection.

Multiple scattering uses the isotropic higher-order approximation from
[Hillaire (2020), section 5.5](https://doi.org/10.1111/cgf.14050). It integrates
second-order light and an energy-transfer factor over 64 spherical directions,
then sums subsequent orders with a geometric series. The 32 × 32 table covers
altitude and solar zenith; a separate 256 × 64 transmittance table resolves long
grazing paths. Segments use the analytic constant-extinction integral, with
`expm1` preserving accuracy in optically thin intervals. The first-order view
integration retains the anisotropic Rayleigh/Henyey–Greenstein phase functions.
The approximation includes sunlight reflected from ground into the atmosphere.
It is not a full angular or spectral transport solution, and accuracy degrades
for strongly forward-scattering dense aerosols.

Up to three atmospheric table sets are cached. Sun movement, source intensity,
observer altitude and bake resolution reuse these tables. Clock updates keep
one background bake in flight and replace any queued request with the latest
edit. The viewport displays the last complete HDR, discs and direct lights
together until the next publication. Synchronous captures use the exact
authored sample. Bake size controls both the cloud detail and the CPU work.

Raster and software path camera rays see the solar disc, phase-lit moon and
stars. The diffuse atmosphere, airglow and cloud layer live in the HDR sampled
for environment lighting. Solar and lunar direct energy comes from their
directional lights. The background discs and stars stay out of environment
sampling, including filtered reflections and secondary path misses. Environment
strength scales the sky; camera exposure sets the overall displayed exposure.
The visible solar disc divides its direct illuminance by the small disc's
solid angle in steradians to approximate its scene-linear radiance.
Cloud shadows and volumetric clouds are outside the single-layer backdrop.

The atmospheric geometry, Beer–Lambert formulation and transmittance-table
coordinates follow the public equations documented in
[Bruneton's atmosphere functions](https://ebruneton.github.io/precomputed_atmospheric_scattering/atmosphere/functions.glsl.html).
The C++ integration and cache implementation are native to this engine.

### Aerial perspective and low fog

On the active Environment entity, set **Aerial perspective** above zero to
apply the procedural recipe's Rayleigh and aerosol density to distant geometry.
Start at 1 for the recipe's density. World Y is altitude above the sky recipe's
reference observer, and the camera-to-surface segment is limited to 100 km.
The shader uses the published sky radiance for the airlight source. It uses a
local exponential density approximation and keeps the existing spherical
atmosphere for the distant sky.

Set **Fog density** in inverse meters to put haze in valleys. Try 0.02 with
**Fog base height** at the valley floor, **Fog falloff height** at 10 m, and
**Fog range** at 500 m. Fog density is uniform below the base, then drops to
37% one falloff height above it. Range caps the length of the fog column along
each view ray, including rays that reach the sky. The fog color follows the
environment light and uses the built-in sky gradient with no assigned texture.
Zero density disables fog. These Level properties support Undo and save
independently of the sky recipe.

Raster and software path modes apply both profiles to the camera segment in
scene-linear space. Their optical depths add before evaluating one combined
transmittance. Path mode applies the approximation up to the first visible hit
or medium-scattering event. Secondary and light-connection rays use the
existing transport. Raster screen-space reflections and refraction reuse the
haze in already shaded pixels. Hybrid world-ray reflection samples and a
refractive surface's own radiance receive extinction along the camera-to-surface
segment. Terrain-cast atmosphere shadows, curved finite segments and spectral
transport are outside this approximation.

`RendererAtmosphereViewGpu.MetricOpticalDepth` compares near, valley, and
elevated surface radiance against an independent numerical integration of the
two density profiles in raster and software Path Reference. The reference
isolates view transport using an unlit receiver and the built-in gradient.
See [outdoor sky validation](../validation/outdoor-sky.md) for the matched
camera captures, hardware timings and clock editor check.

## Persistence and validation

`StaticMeshAsset::terrain` and `EnvironmentTextureAsset::sky` are optional and
backward compatible. Native assets retain both recipe metadata and their normal
mesh/HDR product. Sky recipe version three stores clouds and night controls.
Version two stores ozone density and the multiple scattering selection.
Version-one skies reopen with zero ozone and single scattering. Earlier recipes
reopen with clear sky and neutral night exposure. The optional clock and
camera-segment atmosphere settings belong to the Environment in the Level.
Opening a Level that uses these newer Environment fields requires a build
with the outdoor sky milestone. Older Level files load with the existing
manual sky and disabled finite-segment effects.
Terrain samples use a hashed little-endian float32 bulk file;
an empty field is represented explicitly as flat. The recipe is authoritative,
and native load regenerates the product so it cannot silently disagree with
editable controls. Immutable asset replacement provides the existing project
transaction, undo/redo, save, duplicate, rename and reference behavior.

`assets.procedural_atmosphere` checks an independent analytic ozone-only
Beer–Lambert/Lambertian reference, nonnegative higher-order contributions,
linearity in illumination, ground-to-sky bounce, monotonic absorption and finite
results at the supported density/altitude limits. Native tests also check older
recipes, cloud drift, strict decoding, invalid edit rollback and persistence.

`assets.procedural_geometry` verifies analytic plane normals/tangents, grid
resampling, brush symmetry and rollback, image value semantics, and sky
radiometric invariants. `assets.procedural_authoring` checks actual 16-bit PNG
and signed PFM decoding, shared placements, source-file independence,
immutable publication, active-sun changes, undo/redo and native save/reopen.
Terrain recipe version two stores chunk size and the geometric pixel budget.
Version-one terrain reopens as one full-resolution chunk with LOD disabled, so
loading existing content preserves its original section layout and detail.
Derived LODs are regenerated from the source and are not independent authoring
data.

Terrain with cutouts uses recipe version three. A hashed row-major byte map
records the cut cells. An entirely filled terrain uses version two again,
including the same height data.

`assets.terrain_geometry` checks partial and thin grids, upward winding, complete
area coverage, mixed-LOD seam segments, finite derivative frames, conservative
triangle-interior error, immutable chunk reuse and atomic arc-length strokes.
`scene.terrain_lod` compares actual projections under affine transforms against
their pixel bounds and checks camera selection, full collision, whole-stroke
history, stale-source rejection and both native recipe versions.
`renderer.terrain` compares automatically selected geometry with explicit native
mesh publication in raster, VisBuffer and software primary modes, then checks
camera/extent changes, motion invalidation/recovery and full-resolution reference
ray traversal.

The real editor workflow can be exercised in an isolated project with:

```powershell
python tools/validation/procedural_editor.py cmake-build-clang-development/TajsEngine.exe --hardware --artifacts .codex/temp/procedural-editor
```

It checks viewport and inspector-map pointer capture across presented frames,
live 3D preview, one-step Undo/Redo, Escape and capture cancellation, LOD and sky
controls, native save/reopen and preservation of unrelated documents. Omit
`--hardware` to use WARP.

### Outdoor scene checks

Run these editor workflows with the Development executable. They use isolated
profiles and disposable projects. The region workflow also opens a copy of
the checked-in Hillside sample.

```powershell
$engine = "cmake-build-clang-development/TajsEngine.exe"
python tests/workflows/terrain_regions_editor.py $engine --hardware
python tests/workflows/navigation_authoring.py $engine --hardware
```

The native CPU gate includes `SceneOutdoor`, `SceneNavigation` and
`PhysicsWorld`. The three-region residency test sets a 402,504-byte limit
for one uncut 65 × 65 region, moves the camera to its neighbor and returns.
It checks visible selection, unloaded picking, prop residency and border
normals. A separate physics test drops characters on a loaded cell, after
eviction and again after reloading. The cave test reopens the project, checks
routes both ways and walks a character 20 metres into the passage and back.

`RendererOutdoorHardware` exercises both regions and foliage in raster,
visibility-buffer and software primary views. It then admits one region at
a time and checks surface IDs after each change. `RendererTerrainGpu` checks
LOD changes and history. `RendererMaterialExtensionsGpu` checks material
agreement across rendering paths.

### Recorded terrain/editor verification — 2026-12-08

The development build passed `assets.terrain_geometry` (0.05 s),
`scene.terrain_lod` (0.10 s), the existing `assets.procedural_geometry` (0.42 s)
and `assets.procedural_authoring` (1.38 s) in the 43-test CPU gate. The existing
exact raise/lower cancellation check exposed a float32/double increment mismatch;
the corrected additive brush also passes a new nonintegral-center/radius case.

`renderer.terrain` passed on hardware with the D3D12 API debug layer in 47.206 s.
Its same terrain changed from 1,536 near triangles to 624 far triangles and back
to 1,536 for independent Path Reference. The run compared native mesh publication
across raster, VisBuffer and software primary, changed viewport dimensions, and
verified both invalid motion immediately after a topology replacement and valid
correspondence on the following unchanged frame.

The actual editor workflow passed all three hardware sessions:

| Session | Observed result |
| --- | --- |
| `create-native-assets` | Created the terrain placement and native sky through the editor and saved them. |
| `stroke-and-sky-controls` | Saved a 33 × 25 grid as 12 chunks of 8 cells with a 1.25 px budget; a captured multi-frame stroke changed 127 samples. Release produced one Undo/Redo step, while Escape and pointer cancellation left the saved asset clean. Ozone 2.25, a 32 × 16 bake and multiple scattering Off survived editing and independent toggle Undo/Redo. |
| `reopen-procedural-controls` | Reopened the saved chunk and sky settings, exercised live asset-preview orbit, and retained the exact saved asset bytes. The placement Level and one unrelated material remained byte-identical. |

The passing UI process times were 1.243 s, 2.317 s and 0.943 s. Its report records
the exact commands, executable SHA-256, script/trace hashes and terrain sample
bulk digest at
`.codex/temp/expansion-phase2-20261208/procedural-editor-fixed/report.json`.
CPU and hardware records are `cpu-core-fixed.log`, `gpu-terrain.json` and
`gpu-terrain.log` in the same evidence directory. The first UI attempt stopped
before dragging because focus did not scroll the inspector; the passing workflow
uses the existing inspector scrollbar and retains that earlier failure trace.

`renderer.visibility_pipeline` includes generated terrain across direct raster,
VisBuffer, software primary and path primary modes. `renderer.deformation_motion`
separately verifies exact prior-pose motion across all three camera providers.
