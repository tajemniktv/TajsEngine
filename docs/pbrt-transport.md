# Explicit interfaces and homogeneous media

## Status

This continuation adds native representations and reference path transport for
PBRT relative dielectric interfaces and non-emissive homogeneous media. The
coordinated Windows build, 43 core/import CPU gates, four renderer CPU gates,
and the dedicated analytical transport gate on a Radeon RX 5700 XT have passed.
The corrected-camera hardware gate also passed. The refreshed CPU corpus run
passed managed import, reimport and native reopening for 27/32 documents, up
from the earlier 23/32. The remaining blockers are four hair-material scenes
and the cylindrical curve geometry in `living-room-3`. Source-ray and native
persistence regressions now verify reflected camera frames. Both representative
captures passed with corrected cameras at 160x90, 64 samples and 8 BSDF/phase
events, producing finite HDR output. These results do not establish PBRT render
equivalence.

## Native data and units

The material contract is additive. Existing glTF IOR, thickness, absorption,
scatter and unlit meanings are retained. The following properties append after
the previous 64 material property IDs. Native JSON uses property names and
sparse material-instance masks; appending them does not renumber old properties
or change texture-slot indices.

| Property | Meaning |
| --- | --- |
| `interface_ior` | Zero selects the existing optical mode. A positive finite value selects an explicit ratio `eta_inside / eta_outside`; values below one are valid. |
| `interface_thin` | With an explicit ratio, use a zero-thickness dielectric sheet instead of a refracting boundary. |
| `null_interface` | The surface has no BSDF and is invisible; crossing it can change the participating medium. |
| `medium_interface` | Use the explicit inside/outside medium values at this boundary. |
| `medium_inside_absorption`, `medium_outside_absorption` | Nonnegative finite RGB absorption coefficients, sigma_a, in m^-1. |
| `medium_inside_scattering`, `medium_outside_scattering` | Nonnegative finite RGB scattering coefficients, sigma_s, in m^-1. |
| `medium_inside_anisotropy`, `medium_outside_anisotropy` | Henyey-Greenstein asymmetry parameter g, strictly between -1 and 1. |

The authored geometric normal points toward the outside. Reflection retains
the current medium; transmission chooses the side the outgoing ray enters.
Medium density is independent of optical IOR. An oriented dielectric interface
does not invent a volume thickness or infer absolute IOR from a named medium.

Named PBRT media are resolved to constant values on each native boundary pair.
They are not a new reusable native asset kind. Import keys retain the source
medium identities, including separate inside and outside scopes, and the
managed source retains the original declarations. Editing one resolved native
material does not edit every use of a named source medium.

Camera and CameraComponent add `medium_absorption`, `medium_scattering` and
`medium_anisotropy`, defaulting to vacuum. PBRT captures the exterior medium in
effect at the `Camera` directive. Camera medium edits invalidate path
accumulation, including an anisotropy-only edit. Native component authoring and
serialization preserve the values independently of camera pose.

Sigma_a plus sigma_s must remain finite. Joint validation runs after material
properties and inherited overrides have been applied, avoiding rejection of a
valid final pair because of an intermediate assignment order.

## Optical boundaries

The front side uses an outside-to-inside ratio; the back side reverses that
ratio. The path evaluator uses dielectric Fresnel, Snell refraction, total
internal reflection, and the radiance-mode squared index factor. A ratio below
one is preserved instead of clamped or replaced by its reciprocal.

Explicit zero-roughness dielectrics use delta reflection/refraction. Positive
roughness uses the existing native GGX distribution and sampling. Source
anisotropic roughness still has the importer's diagnosed isotropic conversion.
PBRT spectral IOR is still reduced to a D65/photopic mean, so spectral
dispersion is not reproduced by this import mode.

The thin-sheet mode keeps transmission straight and includes repeated internal
reflections between the two coincident interfaces. For single-interface
reflectance R its net reflectance is `2R / (1 + R)`. It has no volume-exit tint
exemption on its back side and no refractive radiance index factor. The
existing glTF thin/volume distinction remains unchanged when `interface_ior`
is zero.

## Participating transport

For a homogeneous segment of world length d, the extinction is
`sigma_t = sigma_a + sigma_s`, and the unscattered transmittance is
`exp(-sigma_t * d)`. Pure absorption uses that deterministic Beer result.
Scattering uses an RGB-channel mixture to sample the free-flight distance and
divides collision and survival contributions by the actual mixture density.
The single-scattering albedo is the physical ratio `sigma_s / sigma_t`; it does
not pass through the separate artist-facing multiscatter-color fit.

Henyey-Greenstein sampling and evaluation share the existing phase implementation.
Positive g favors forward travel. A path may scatter before any geometry hit,
including when its current medium extends to infinity. In a purely absorbing
unbounded medium, channels with positive extinction have zero background
transmittance and exactly zero-extinction channels retain the background.

Null boundaries are traversed without consuming a BSDF/phase bounce. They
remain in the ray scene but are omitted from ordinary raster depth, color,
shadow and visibility coverage. Software primary guides skip them to identify
the visible surface behind them. Path lighting requests that would reuse
raster/visibility primary data instead select software primary and report
`MediumInterfacePrimary`; mixed zero-area point/line scenes report the explicit
`NonTriangleMediumTransport` limitation.

Surface and volume next-event light connections integrate transmittance through
successive medium boundaries. Null and index-matched boundaries permit a
straight connection. Smooth explicit thin sheets additionally apply their
two-interface transmission. A refractive index jump generally needs a bent
connection; the renderer does not approximate it with a false straight
transparent shadow. Such paths are explored through sampled surface transport.

Explicit medium transitions replace participating coefficients while preserving
the existing optical stack identity of a surrounding glTF volume. Legacy glTF
volume entry/exit still uses mesh-instance tracking and its four-entry stack.
PBRT interfaces use their authored sides rather than assuming every boundary
belongs to the same closed mesh instance. Source authors remain responsible
for consistent region boundaries, as in PBRT.

## Camera frames

PBRT stores a world-to-camera transform at the `Camera` directive. The importer
inverts it and retains the complete camera-to-world matrix in the native entity
transform. PBRT's projective raster convention maps image-right to camera +X
and image-up to camera +Y. A reflected camera frame therefore cannot be replaced
by a proper yaw/pitch/roll rotation without changing at least one image axis.

Native camera evaluation retains its existing X/Z orientation extraction and
derives `reflected_y` from the authored Y basis. The projection carries that Y
reflection for perspective and orthographic cameras. The authored matrix is the
persistent source of parity; no independent CameraComponent toggle is added.
Camera-centered primary-ray reconstruction and raster projection use the same
effective projection. Camera-facing raster operations retain physical material
sidedness, and a parity change invalidates accumulated camera history.

The camera regression uses the exact reflected transforms from `glass-of-water`
and `teapot-full`, plus an ordinary LookAt camera. Independent expected world
rays at the image center, right quarter, and upper quarter check source inversion,
native evaluation, forward projection and ray reconstruction. The checks repeat
after native Level roundtrip, durable managed-asset reopening with original
sources offline, and managed reimport. Before the parity correction, both corpus
cameras preserved the center/right rays but reversed the vertical image axis;
the upper-quarter directions differed by approximately 10.135 degrees.

## Camera clipping

Near/far clipping controls visible primary surfaces. It does not erase the
underlying medium's spatial extent. Explicit medium/null boundaries can be
traversed before the near plane or after the far plane while ordinary surfaces
outside the visible interval are skipped. A clipped explicit boundary updates
its density side without producing a visible BSDF event. The remaining visible
interval is carried across those topology crossings and becomes unbounded only
after a true surface or volume-scattering event.

Perspective rays begin at the camera position. Orthographic rays retain the
engine's existing convention of starting on the near plane. Medium distances
are measured from those ray origins. Instance transforms do not renormalize a
ray's local direction, so the intersection parameter remains a world distance.
PBRT homogeneous media have no spatial density transform: source `scale`
multiplies sigma_a and sigma_s once, while geometry scaling changes distance.

## Current limits

- The native renderer is RGB. Spectral medium coefficients use a diagnosed
  D65-weighted RGB approximation; non-sRGB source color spaces still require
  explicit conversion.
- Import supports non-emissive `homogeneous` media. Spatial density grids,
  clouds, NanoVDB, volume emission, and named measured-medium presets are
  rejected. Declare named media before cameras or shapes that use them.
- Ordinary raster and VisBuffer lighting remain approximate surface previews;
  they do not integrate volumetric extinction/scattering along view rays.
- Project settings and the capture CLI allow at most 8 BSDF/phase events.
  Null/clipped-boundary crossings use an independent budget of 64, and direct
  light connections allow 32 medium crossings. A topology crossing consumes no
  BSDF/phase event. Exhausted traversal budgets terminate the contribution
  instead of risking an infinite loop.
- Next-event estimation samples native analytic lights. Emissive meshes and the
  environment are reached by continuation sampling; difficult volumetric
  caustics can converge slowly. This work does not add PBRT's integrators,
  spectral transport, area-light importance sampling or bidirectional methods.
- Hair/fiber BSDFs and curve geometry, subsurface, measured and mixed materials,
  and adaptive geometric displacement remain separate import/transport gaps.

## Verification contract

`assets.pbrt_import` adds source scoping, relative IOR below one, thin/null
semantics, scaled physical coefficients, camera initial-medium capture,
managed offline reimport, stable material identities, properties above mask
bit 63, finite extinction, and valid inherited-pair assignment-order checks.
The camera-frame source/native roundtrip fixtures above also passed in the
refreshed coordinated Windows run.

`renderer.pbrt_transport` includes a compute oracle using the actual shared
shader functions for Snell refraction, total internal reflection, front/back
IOR ratios, Fresnel, smooth-delta radiance weights, thin-sheet internal
reflection, explicit coefficient/albedo values and unbounded Beer channels.
Its rendered fixtures cover two independent boundary meshes, reversed
inside/outside declarations, camera and shadow Beer paths, depth-one null
traversal, both near and far clipping, and the analytical single-scatter slab
integral. Camera tests also change absorption, scattering and anisotropy without
republishing geometry and check accumulation reset and stable resumption. An
empty ray scene with camera scattering and a finite local light checks that
medium lighting remains finite and positive without published mesh geometry.

On December 8, 2026 the coordinated development build passed, followed by all
43 selected CPU gates, including `assets.pbrt_import`. The dedicated
`tajs_pbrt_transport_test` passed on the Radeon RX 5700 XT in 56.078 seconds with
`--hardware --debug-layer`. This required the D3D12 API validation layer; GPU
shader instrumentation was not requested. The shared-shader mathematical
oracles, Beer and single-scattering image assertions, clipping/null traversal,
empty-scene camera scattering, and camera-history reset checks all completed.

After correcting reflected-camera parity, the full Windows build and all
43 core/import CPU gates passed again in 3.566 seconds, including the exact
PBRT source-ray and offline native-persistence fixtures. Four renderer CPU
gates also passed in 0.214 seconds. The focused `tajs_camera_projection_test`
passed on the Radeon RX 5700 XT with `--hardware --debug-layer` in 0.985 seconds.
It covers finite/infinite perspective and orthographic cameras, both parities,
seven primary routes, front/back coverage, tangent normals, camera-history
reset, default-Level preservation, and sky rays at a large world origin.

Evidence is retained under `.codex/temp/expansion-phase2-20261208/` in
`gpu-pbrt-fixed.log`, `cpu-camera-final.log`, `cpu-renderer-camera-final.log`,
`gpu-camera-correctness.log`, and their JSON command/status records.
The refreshed `pbrt-corpus-camera-final/report.json` records 27/32 successful managed imports,
unchanged reimports and native level reopenings. `glass-of-water`, `staircase2`,
`teapot-full`, and `volumetric-caustic` now pass all three conversion gates.
`living-room-3` advances beyond its medium declarations and fails explicitly
at its next unsupported construct: 400,000 cylindrical curve records in
`models/.pbrt`. The other four failures remain hair materials in `curly-hair`,
`furball`, `hair-curl`, and `straight-hair`.

All 32 root scene SHA-256 values match the earlier recovery report. The current
corpus executable SHA-256 is
`a486011566b66a7bf210933573ccc2bdad4274215aea4816ca524ad51b2458f7`.
The corpus runner records rendering as not run. Representative scene captures
are recorded separately below; neither conversion nor the focused analytical
gates establish source-renderer equivalence.

### Representative imported-camera captures

`tools/validation/pbrt_render_scenes.py` creates isolated native projects and
uses the imported camera, including its pose and optics. It removes the local
default sun created by level placement while preserving imported lights and
emissive materials. An imported environment remains active; a source with no
environment gets an explicit zero-strength environment so the editor preview
gradient cannot add unintended fill light. Native entity listings discover
linked camera/environment IDs, and native reopening validates the authored
level before capture. Imported entity and asset records are checked for changes.

```powershell
python tools/validation/pbrt_render_scenes.py `
  --exe cmake-build-clang-development/TajsEngine.exe `
  --corpus .codex/references/assets `
  --output .codex/temp/expansion-phase2-20261208/pbrt-authored-camera-review `
  --backend hardware
```

The default selection is `glass-of-water/scene-v4.pbrt` and
`teapot-full/scene-v4.pbrt`, at 160x90, 64 samples and 8 path events. The helper
requires a new artifact directory, retains per-command logs and the original
placed level, checks the capture budget and PNG/PFM dimensions, and rejects
negative/nonfinite HDR values or an entirely black result. Its report records
camera settings, source/executable/image hashes and the native providers.
These captures check native imported-camera execution and finite output; they
do not establish PBRT renderer equivalence or converged caustic illumination.

The final December 8 hardware run passed both default scenes in 8.728 seconds including
isolated import, placement and capture preparation. Evidence is retained at
`.codex/temp/expansion-phase2-20261208/pbrt-authored-camera-final/report.json`.
Both capture records report `camera.reflected_y: true`, preserving the reflected
source frames verified by the independent ray and native-persistence fixtures.
Both captures used the requested software path provider with no fallback and
the same final executable SHA-256 as the refreshed 27/32 corpus run above. GPU shader instrumentation
was not requested for these scene captures; the dedicated analytical test above
separately required API validation.

| Scene | Capture process | Linear RGB mean | Linear channel range |
| --- | --- | --- | --- |
| `glass-of-water` | 4.278 s | [0.280343, 0.426972, 0.526301] | [0, 10.186913] |
| `teapot-full` | 2.368 s | [0.304063, 0.296433, 0.305290] | [0, 12.679138] |

The PNGs, raw PFM images and per-capture JSON are under that report's
`samples/01-glass-of-water/Capture/` and `samples/02-teapot-full/Capture/`
directories. Each image stem is `Imported-path-reference`. All HDR values were
finite and nonnegative; the means and ranges are execution evidence, not image
accuracy scores. Source root hashes and imported native entity/asset records
were unchanged through preparation and capture. The only level authoring was
selection of the linked imported camera/environment, removal of the synthetic
default sun, and a zero-strength environment for `glass-of-water`, whose source
has no infinite light. Its imported emissive mesh and `teapot-full`'s environment
texture were retained.

## Sources

- [PBRT v4 input format: participating media and materials](https://pbrt.org/fileformat-v4)
- [PBRT dielectric and thin-sheet BSDFs](https://pbr-book.org/4ed/Reflection_Models/Dielectric_BSDF)
- [PBRT homogeneous medium implementation](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/media.h)
- [PBRT camera and graphics-state capture](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/scene.cpp)
- [PBRT projective camera and raster conventions](https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models)
