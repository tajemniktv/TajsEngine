# Source import contracts

An imported source becomes native meshes, materials, textures and a Composition.
Opening a saved Composition uses those native assets. The source converter is
needed again only for import or reimport. Source identities, dependency
fingerprints and import diagnostics are retained with the assets.

This document describes the implemented conversion contract. Successful parsing
does not establish visual equivalence with the source renderer. Render settings
are project settings; an imported scene does not silently replace them.

## glTF 2.0 and GLB

The importer supports JSON, embedded-buffer and GLB sources, sparse and
quantized accessors, Draco geometry, both EXT and KHR meshoptimizer buffer-view
compression, Basis/KTX2 textures and WebP. Native meshes retain point, line and
triangle primitive modes, vertex colors, two UV sets, sampler settings and
texture transforms. GPU-instancing inputs become reusable native mesh placements.

Skin palettes and every nonzero influence, morph deltas and default weights,
node hierarchy, visibility, cameras and punctual lights survive native import.
Animation clips retain step, linear and cubic-spline interpolation. Supported
animation pointers address native node, material, camera and light properties;
animation evaluation operates on each placement without modifying the authored
Composition. Material variants retain named per-primitive mappings. The editor
provides clip playback/seek/pause and variant selection.

Material inputs include metallic/roughness and specular/glossiness workflows,
unlit, clearcoat, sheen, specular, transmission, volume attenuation, diffuse
transmission, IOR, dispersion, iridescence, anisotropy, emissive strength,
retroreflection and scatter. Image-based environment sources retain their RGBD
radiance mip levels, diffuse spherical harmonics and orientation. Accepting an
input extension does not by itself prove rendered agreement with its sample
reference. Required extensions without a native implementation fail explicitly;
unsupported optional material extensions produce a warning.

The December 8 continuation was checked against Khronos
`glTF-Sample-Assets` revision `e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea`:
153 models and all 345 source documents passed import, native placement/reopen,
feature-count retention and the CPU animation/deformation probes. A separate
final-build hardware run also captured all 345 documents, including compressed
and embedded variants: one 128 × 96 lighting frame each, valid PNG/PFM artifacts
and finite scene-linear RGB. This hardware smoke result does not qualify every
animation time, material variant, path configuration or extension's rendered
reference appearance. [The render validation record](../validation/gltf-render-validation.md)
documents the exact scope, executable/runtime hashes, the two KTX2 failures
found and corrected during qualification, and the preserved earlier attempts.
Reproduce conversion checks with `tools/validation/gltf_samples.py --phase
roundtrip --probe-exe <built probe>` and hardware captures with
`tools/validation/gltf_render_samples.py`.

## PBRT v4

The native `.pbrt` reader has no PBRT runtime dependency. It stages the following
constructs into native assets and entities.

| Construct | Native result |
| --- | --- |
| `WorldBegin`, `AttributeBegin`/`AttributeEnd` | Scoped authoring state |
| `Identity`, `Translate`, `Scale`, `Rotate`, `LookAt`, `Transform`, `ConcatTransform` | Validated affine transforms |
| `CoordinateSystem`, `CoordSysTransform` | Named transform state |
| `Include` | Shared parsing state, paths relative to the initial scene directory |
| `Import` | Isolated named definitions, paths relative to the initial scene directory |
| `ObjectBegin`, `ObjectEnd`, `ObjectInstance` | Shared geometry and parented instance entities |
| `trianglemesh` | Indexed triangles, positions, normals and UVs |
| `plymesh` | ASCII, little-endian or big-endian PLY geometry |
| `bilinearmesh` | Two triangles per patch, with an approximation diagnostic |
| `sphere`, `cylinder`, `disk` | Tessellated meshes, including supported clipping parameters |
| `ReverseOrientation` | Reversed triangle winding and normals |
| Perspective and orthographic cameras | Native camera components, aspect and clipping parameters |
| `point`, `spot`, `distant` lights | Native punctual/directional components |
| Diffuse area lights | Emissive mesh materials |
| `infinite` light | Native environment texture and full orientation |

Film dimensions determine the imported camera aspect. The perspective field of
view is converted from PBRT's shorter-axis convention to a vertical field of
view. Finite aperture cameras currently become pinhole cameras with a diagnostic.
Camera transforms retain reflection in their native entity basis. Evaluation
derives projection parity from that basis so a reflected source camera preserves
both its horizontal and vertical film directions through native save/reopen.
Off-center screen windows and animated transforms are rejected. `TransformTimes`
is parsed, but only `ActiveTransform All` is supported. Legacy `WorldEnd` and
`TransformBegin`/`TransformEnd` are accepted for converted scenes.

### Materials and textures

`diffuse`, `coateddiffuse`, `conductor`, `coatedconductor`, `dielectric`,
`thindielectric` and `diffusetransmission` map to the native RGB material model.
Coating and conductor mappings emit diagnostics because the native BSDF differs
from PBRT's spectral layered material. Spectral conductor eta/k values are kept
as spectra while normal-incidence Fresnel reflectance is evaluated, then the
reflected spectrum is integrated under D65 into native metallic RGB F0. RGB
eta/k pairs use a diagnosed per-channel approximation. PBRT's roughness-to-alpha convention is
converted to the native perceptual roughness convention; unequal U/V roughness
currently becomes an isotropic geometric mean with a diagnostic.

Implemented texture nodes are constant, UV imagemap, constant-color 2D
checkerboard, scale and mix. Imagemaps retain UV scale/offset, repeat or clamp
addressing, and supported native image data. Float and spectrum textures have
separate namespaces, as in PBRT.

Image encoding follows PBRT v4: PNG defaults to sRGB, other formats default to
linear, and explicit `encoding` applies to both float and spectrum textures.
The same source file can produce separate linear and sRGB native assets without
aliasing the two interpretations. Generated color checkerboards retain their
sRGB encoding; numeric checkerboards retain signed linear float data.

Image inversion, texture-driven scale/mix and texture-driven roughness are baked
to linear native images up to 4096 pixels per edge. Roughness is stored in the
native G channel; the B channel retains full metalness for conductors. Float
imagemaps use PBRT's default bilinear convention: nonopaque alpha when present,
otherwise the RGB average, with source encoding applied before scale/inversion.
Nested images must share UV mapping and wrap modes. Mismatched mappings, nested
checkerboard images, black border addressing and arbitrary gamma encoding
fail explicitly. The importer reports 8-bit quantization and
nonlinear/filtering differences introduced by baking. Normal-map files are
retained; arbitrary source tangent vectors are not reconstructed.

Shape `alpha` retains constant or textured coverage. A texture is packed with
the surface's base color into a native linear RGBA map, preserving their common
UV transform and wrap modes. The separate PBRT alpha input supplies coverage;
an unrelated alpha channel in the RGB reflectance image does not multiply it.
Packing uses the same 8-bit color-map baking policy described above and rejects
incompatible mappings or coverage outside `[0, 1]`. Each authored shape alpha
scope receives a separate native material identity, so different masks on a
shared named material survive native reopening and managed reimport.

Material `displacement` is PBRT's bump-height input. It becomes a linear float
height texture in meters with the original UV transform and wrap modes. Signed
values, source scale and HDR height precision survive PFM staging. Float texture
expressions use floating-point baking instead of 8-bit color quantization. The
native evaluator uses world-space surface and UV differentials, including the
smooth-normal curvature term; it does not assume one UV unit equals one meter.
This changes the shading normal, not mesh positions or silhouettes. A source
material specifying both a normal map and displacement is rejected as ambiguous.
Shape-level `plymesh` displacement has different semantics: it changes geometry
through adaptive tessellation and is rejected until that geometry conversion is
implemented. It is never silently discarded.

`diffusetransmission` retains both source reflection and transmission rather than
turning the material into a transmission-only surface. Its default coefficients
are 0.25 each, and source scale is applied before the source's per-channel clamp.
The native scalar mixture is reparameterized to recover both RGB lobes. Color
pairs or texture ranges that cannot fit that bounded mixture are rejected;
spectrally complementary lobes require a richer native representation.

RGB colors, constant scalar spectra, inline wavelength/value pairs, spectral
files and all 88 aliases in the pinned PBRT spectrum registry are supported.
This includes silver, copper, gold and the other named optical constants,
named glass IOR, CIE illuminants and camera response curves. Spectral files
enter the managed source dependency closure and remain available for offline
reimport. Sampled/file spectra are zero outside their authored wavelength
interval; named tables use PBRT's endpoint extension and illuminant luminance
normalization. Conversion uses CIE 1931 at 1 nm from 360 through 830 nm,
D65 weighting for reflectance, and direct integration for emitted radiance.
Out-of-gamut RGB is clipped with a diagnostic. Dielectric dispersion becomes a
D65/photopic mean IOR. Mixed chromatic RGB and spectral conductor eta/k are
rejected because PBRT's RGB-to-spectral reconstruction is not implemented.

Normalized blackbody spectra accept one temperature, as in PBRT v4. The separate
light `scale` is applied once; mesh emitters and punctual lights retain the same
normalized spectrum and source intensity. This import conversion does not add
spectral rendering or reproduce metamerism, wavelength-dependent angular
reflection or dispersion. Data provenance and integration details are in
`thirdparty/pbrt_spectra/README.md`.

Ordinary `dielectric` materials now use an explicit oriented interface ratio,
including values below one such as an air/ice boundary. They refract through
the actual boundary and do not acquire an invented glTF thickness. Zero
roughness selects a specular delta event. `thindielectric` retains its distinct
zero-thickness two-interface reflection/transmission model. The original
glTF IOR/thickness interpretation remains a separate native mode.

`MakeNamedMedium` supports non-emissive `homogeneous` media with RGB or scalar
`sigma_a`, `sigma_s`, `scale`, and Henyey-Greenstein `g`. Sampled/named coefficient
spectra use an explicitly diagnosed D65-weighted RGB approximation without a
reflectance clamp. Coefficients are in inverse metres; source `scale` applies
once. Shape transformations change the measured world distance, not the
homogeneous coefficients. `MediumInterface` preserves inside/outside scoping,
including an explicit exterior medium; equal names do not create a transition.
Native material identities include the medium pair so sharing a named BSDF
does not merge different density boundaries. The camera captures its current
exterior medium when `Camera` is specified. Declare a named medium before a
camera or shape that uses it.

`interface` becomes an invisible native boundary. Reference path transport
crosses it without a BSDF bounce, updates the current medium, and evaluates
Beer attenuation and physical volume scattering. Direct light connections
traverse null boundaries as well. Ordinary raster/VisBuffer lighting remains a
surface preview; path lighting requests with explicit media select and report
software primary traversal. Native coefficients, camera values and scoped
material identities participate in persistence and managed reimport. See
[PBRT transport](pbrt-transport.md) for clipping semantics, limits, and the
completed analytical, corpus and representative render checks.

Non-sRGB source color spaces, heterogeneous or emissive media, measured medium
presets, hair, subsurface, measured and mix materials remain unsupported. They
are rejected instead of being substituted with a default surface. Area-light
power normalization is not implemented; radiance-authored diffuse emitters are
supported. Point/spot power and distant/infinite illuminance normalization are
converted into the native light units.

PFM, Radiance HDR and OpenEXR environments use the native HDR decoder, including
grayscale PFM, both PFM endiannesses and scale factors. PBRT v4's equal-area environment map is resampled into the native
latitude/longitude HDR layout. Environment orientation is retained as a full
transform. Portal polygons affect PBRT sampling rather than scene radiance, so
they produce a sampling diagnostic. HDR payloads remain part of native assets.

The PLY reader accepts standard scalar property types, complete normals, and
the common UV aliases. Polygon faces are triangulated by ear clipping, including
planar concave faces. Unknown properties are skipped; PLY vertex colors and
face-varying attributes are not currently retained. Malformed counts, invalid
indices, nonfinite geometry and truncated binary payloads are rejected.
Unusable PLY normals and zero-length authored triangle normals can be rebuilt
from their triangle geometry. Collapsed triangles keep a finite unused shading
frame; normal and direction validation for cameras/lights remains strict.

Integrator, sampler, filter and accelerator declarations are parsed and reported
as source rendering options. They do not alter native project transport, shadow,
GI, reconstruction or presentation settings. Unsupported shape/material/light
kinds fail explicitly. Parser errors include their source location; conversion
errors identify the unsupported construct. Payload and nesting limits bound parsing.

Use relative dependency paths for portable managed sources. The importer records
the files it actually reads; the original PBRT text is not rewritten into a new
path dialect.

## Blender

`.blend` import uses an installed Blender as an **import-time evaluator**. Set
`TAJS_BLENDER_EXECUTABLE` to an explicit executable, or use an installation under
the standard Blender Foundation directory. The bridge runs in background mode
with factory startup and automatic Python execution disabled; it does not save
the input file or change Blender preferences.

The bridge evaluates the active scene at its current frame. Mesh modifiers,
current armature deformation, current shape keys, curves, text and dependency
graph instances are converted into mesh geometry before GLB staging. Hierarchy,
stable source names, local object visibility, cameras, punctual lights, material
textures and a supported World background are retained. Animation is currently a
static evaluated snapshot and is reported as such. Area lights are retained as
transforms with a diagnostic; they are not yet converted into native emitters.

The material boundary is Blender's glTF material export contract. Complex
procedural shaders are diagnosed and may require baking in Blender. UDIM,
sequence and movie textures are rejected. World import supports a direct
Background with constant strength and constant color or an equirectangular
environment image. Complex World graphs and mapping-node rotations are
diagnosed. Image data is exported in linear HDR without a display view transform.

Managed imports write a `.blend.tajs-source.json` manifest and copied dependency
closure. Linked Blender libraries, external images and evaluated-file paths are
remapped on subsequent imports. The manifest stores stable original identities
and relative snapshot locations, so managed reimport can work after the original
source directory moves. A saved native scene can be opened without Blender.

For managed reimport, the engine validates the manifest and stages only its
declared main file and dependency closure in a private short directory before
Blender opens the document. This handles Windows path limits in Blender's main
file loader without changing the persistent source locations. Relative
evaluation-file locators, such as `//Tone.wav`, resolve against the original main
file or linked-library directory before remapping. Original identities and
snapshot keys remain stable across this staging step. The closure is limited
to 1 GiB; main, manifest and dependency changes during evaluation reject the
import before native publication.

## FBX

The ufbx-backed reader imports geometry, material/image bindings,
hierarchy, geometric transforms and instances. It retains per-corner COLOR0,
local visibility, perspective/orthographic cameras and punctual/directional lights.
Rest meshes, skin palettes, all nonzero weights and progressive blend-shape
targets become native deformation assets. Each take becomes a native animation
clip; layered curves, pivots and Euler rotation are evaluated through ufbx at
at least 60 Hz with source keys retained. Step boundaries use neighboring native
float times. Node visibility tracks are retained. Unsupported animated property
channels retain their authored default and emit a diagnostic.

Native linear blend skinning is exact for the supported linear/rigid source
contract; dual-quaternion skinning is a diagnosed approximation. Stacked skin
deformers require an evaluated deformation cache and are rejected. External
vertex-cache animation is not evaluated. Physical light units vary between FBX producers, so conversion emits a
unit diagnostic. Nonphysical attenuation is mapped to inverse-square falloff
with a diagnostic. Area and volume lights are not yet native emitters.

## Validation

`tests/pbrt_import.cpp` exercises parser scopes, source-relative dependency
resolution, shared instances, cameras, light/emission units, material roughness,
orientation, UVs/tangents, repaired normals, independent diffuse reflection and
transmission, signed bump heights, shape coverage through offline native
reopening and managed reimport, malformed inputs, PLY ASCII/binary formats
and PFM/HDR round trips. `tests/fbx_import.cpp` includes camera, light,
hidden-parent, per-corner-color and rig fixtures. Its rig checks compare native
poses and deformed vertices against ufbx evaluation, including geometric
transforms, progressive blend targets, multiple takes and more than four skin
influences. `tests/fbx_project.cpp` checks durable native import/reimport.

`tests/workflows/blend_import.py` is an optional installed-Blender integration gate. It
creates an isolated scene with evaluated geometry, a linked library, external
image, relative evaluation-file locator, camera, light and World; imports it
with managed dependencies; moves the original fixture directory; then checks
reimport identities, hierarchy, source fingerprints and native reopening.
The December 8, 2026 Blender 5.3 run passed with a 273-character managed main
path and 317–329-character dependency paths. Reopening native assets also passed
with Blender deliberately unavailable. This checks evaluated import and native
storage behavior; it does not establish source-renderer visual equivalence or
animation-clip import.

`tools/validation/pbrt_scenes.py` runs selected reference scenes through native
managed import, reimport, placement and reopening. It writes per-step logs and a
JSON report outside the corpus. These gates establish conversion and native
round-trip behavior. Visual fidelity, motion, spectral effects and source
renderer equivalence require additional targeted render validation.

The completed recovery baseline on December 8, 2026 passed managed import,
unchanged reimport and native placement/reopening for 23 of 32 `scene-v4.pbrt`
documents. The subsequent explicit-interface/homogeneous-medium run passed
**27/32** through all three gates. `glass-of-water`, `staircase2`, `teapot-full`,
and `volumetric-caustic` are the four additional passing documents. The current
remaining blockers are:

| Documents | First unsupported construct |
| --- | --- |
| `curly-hair`, `furball`, `hair-curl`, `straight-hair` | Hair material |
| `living-room-3` | Cylindrical curve geometry: 400,000 records in `models/.pbrt`, exposed after its medium declarations became supported |

These downloaded PBRT scene directories have no Git revision or dirty-state
metadata. The report records each root document's SHA-256; all 32 were unchanged
from the recovered baseline. No PBRT corpus render-fidelity result is implied by
the conversion counts.

The explicit-interface/homogeneous-medium implementation's coordinated Windows
build and all 43 core/import CPU gates, including `assets.pbrt_import`, passed on
December 8, 2026. The analytical `tajs_pbrt_transport_test` also passed on a Radeon RX 5700 XT with the
D3D12 API validation layer (`--hardware --debug-layer`) in 56.078 seconds.
After correcting reflected-camera parity, the full build, all 43 core/import
CPU gates and four renderer CPU gates passed again. This includes the exact
glass/teapot source-ray comparisons and their offline managed-native
persistence checks. The focused hardware camera test passed in 0.985 seconds
with API validation, covering both parities, perspective/orthographic rays,
raster front/back coverage, tangent normals, sky rays and camera-history reset.
Current evidence is under `.codex/temp/expansion-phase2-20261208/` in
`pbrt-corpus-camera-final/report.json`, `cpu-camera-final.log`,
`cpu-renderer-camera-final.log`, `gpu-pbrt-fixed.log`, and
`gpu-camera-correctness.log`, with JSON command/status records for the latter gates.
The refreshed corpus remains 27/32 with the same five explicit unsupported
constructs. Its executable SHA-256 is
`a486011566b66a7bf210933573ccc2bdad4274215aea4816ca524ad51b2458f7`.
The corpus report records
rendering as not run. A separate hardware run of
`tools/validation/pbrt_render_scenes.py` passed `glass-of-water` and `teapot-full`
at 160x90, 64 samples and 8 BSDF/phase events in 8.728 seconds including preparation.
It selected the linked imported cameras, preserved imported lights/emission and
the teapot environment, removed the synthetic default sun, and explicitly
disabled the preview gradient when the glass scene had no source environment.
Imported native entity/asset records and source root hashes were unchanged.
Both captures used the requested software path provider with no fallback and
produced finite nonnegative HDR output. Their report is
`pbrt-authored-camera-final/report.json` under the same evidence root. Both
records preserve the reflected source cameras as `camera.reflected_y: true`,
and use the same final executable hash as the refreshed corpus run. These are
native render smoke checks, not PBRT equivalence or convergence measurements.
See [the transport contract](pbrt-transport.md) for the analytical cases,
capture statistics and remaining rendering limitations.

## References

- [PBRT v4 file format](https://www.pbrt.org/fileformat-v4)
- [PBRT v4 transform/scoping implementation](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/scene.cpp)
- [PBRT dielectric and thin dielectric models](https://pbr-book.org/4ed/Reflection_Models/Dielectric_BSDF)
- [PBRT homogeneous medium implementation](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/media.h)
- [PBRT equal-area mapping implementation](https://github.com/mmp/pbrt-v4/blob/96347e744107f70fafb70eb6054f148f51ff12e4/src/pbrt/util/math.cpp)
- [PBRT v4 roughness convention discussion](https://github.com/mmp/pbrt-v4/issues/479)
- [Blender glTF export API](https://docs.blender.org/api/main/bpy.ops.export_scene.html)
- [Blender library relocation API](https://docs.blender.org/api/main/bpy.ops.wm.html#bpy.ops.wm.lib_relocate)
