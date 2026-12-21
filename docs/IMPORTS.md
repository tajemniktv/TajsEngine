# Material and texture import specification

Import converts supported source materials into editable
[native materials](MATERIALS.md) and [texture bindings](TEXTURES.md).
The [Design](DESIGN.md#native-import-and-reimport) owns source identity,
staging, acceptance and reimport. This page defines the mapping and the
evidence needed to establish that it preserves a source value.

## Conversion contract

- Record the source member, material slot, dependency and interpretation for
  each binding. Keep encoded dependencies available for reimport alongside any
  adapter-generated bake. Retain source identity through storage and product changes.
- Resolve each binding's role, transfer, channel, factor, UV set, transform
  and sampler from the file or a declared adapter rule. Decode RGB before
  multiplying by linear factors. Treat alpha and numeric channels as data once
  the source encoding has been resolved. The same bytes may feed multiple uses.
- Apply source factors and conversions in their specified order. A bake or
  repack must preserve each input's meaning, mapping and dependencies. Keep
  distinct mappings independent where expressible. Declare resampling, bake
  precision and scope, and report a mapping that cannot be represented.
- Use declared source coverage separately from transmission and other optical
  properties. Identify the adapter rule when a format is ambiguous. Report
  missing, generated, baked, approximated and unsupported inputs by source member.
- Keep reimport conflicts and authored overrides visible. Publish the result
  against the revision that requested it. Where an adapter supports missing
  image recovery, report the omitted binding and its repair route. Treat corrupt
  images, invalid values and ambiguous dependencies as distinct outcomes.

## Reviewing a model or image

In an open project, select one source for Import, Reimport or Relink.
Review covers glTF/GLB, OBJ with MTL, FBX, Blender, PBRT v4 and standalone
textures and environments.
Review the Scene tree, search by member or diagnostic, and select a row
to inspect native IDs, paths, bindings and available actions. **Problems
only** filters the list. Repair a file and choose **Retry source** to read it
again. Cancel leaves the proposal unpublished. After acceptance, use Undo.

- Follow dependency links from a node to its mesh, materials and images.
  Search the available targets by name or ID. For a standalone image,
  compare the old and incoming thumbnails and check which assets use it.
  HDR previews clamp the display range. Texture 2D also offers color
  interpretation, compression and mipmap choices.
- Choose an owned asset or reference an existing Material, Material
  Instance or Texture 2D. Referenced assets keep their own definitions and
  provenance. A rename can be matched to a retained member. Check uncertain
  index matches again when the source changes. Removed assets stay available.
- Material fields and slot assignments compare the last accepted source
  with the working and incoming values. Independent changes merge. Resolve
  a conflict with **Keep local** or **Use source**. Reset on a material
  property restores the accepted source value. A missing image cannot clear
  a saved binding. Recovery can retain it pending repair. When Blender
  cannot evaluate a shader graph completely, review protects its bindings
  and retains existing image products until the source is repaired.
- Review changed hierarchies as a unit. **Preserve** keeps the current
  entities. **Replace** assigns fresh IDs and leaves old overrides dormant.
  Multi-select creates new groups without individual reviews. **Cancel**
  finishes the current group of up to four files and skips the rest.
  Refresh an existing group separately.
- Check **Save group** before accepting. A pre-existing dirty edit on an
  affected document defers automatic persistence. Save the group together.
  A placement in the destination Scene needs its own save.

[Command-line review](DEVELOPMENT.md#inspect-a-model-or-image-import) uses the
same mapping and conflict decisions.

## Source mapping

The table describes current adapter paths. An approximation can preserve selected values while changing how the material behaves in the source renderer.

| Source | Color, data and roughness | Coverage and optical inputs |
| --- | --- | --- |
| [glTF and GLB](../engine/assets/gltf.cpp) | Base color and emission use sRGB RGB and linear factors. Roughness is G and metallic is B, both linear and multiplied by their factors. Occlusion is R with separate strength. Normal RGB is linear with separate XY scale. | `OPAQUE`, `MASK` with cutoff and `BLEND` determine coverage. Base alpha combines the linear factor, texture alpha and vertex alpha where used. Preserve `doubleSided`. Transmission, thickness and attenuation are separate. |
| [Blender](../tools/import/blender_shading.py) | At the saved frame, supported Principled inputs become native color, roughness, metallic, emission and normal bindings. The bridge packs roughness into G and metallic into B. It directly passes through compatible images and evaluates or bakes other supported inputs. | Supported Alpha inputs become base alpha. Linked or fractional Principled alpha selects native blend. The bridge maps backface culling, selected transparent mixes and selected optical inputs. It does not generally reproduce the source node tree or coverage method. |
| [FBX](../engine/assets/fbx.cpp) | Interpret the shader family and map roles supplied by ufbx. PBR roughness and metalness maps ordinarily take R, with G/B for a recognized glTF-family shader. Glossiness is inverted when used for roughness. Legacy Lambert/Phong uses a native shading approximation, with specular exponent `n` mapped to roughness `sqrt(2/(n+2))`. | Explicit opacity can be packed with base color. Shared image alpha or separate opacity luminance participates according to the adapter rule. Legacy transparency is inverted to opacity. Physical transmission is mapped separately for supported PBR inputs. Transmission depth has no unambiguous native thickness mapping. |
| [OBJ and MTL](../engine/assets/obj.cpp) | `Kd`, `Ks`, `Ke` and their color maps supply base, specular and emission. `Pr` and `Pm` supply explicit roughness and metallic. `map_Pr` takes precedence over `map_Ns`. `Ns` and `map_Ns` use the Phong approximation above, with the sampled `map_Ns` scaling the exponent. Scalar maps use the selected linear channel or the adapter's weighted RGB default and supported gain and bias. | `d` is opacity and `Tr` is its complement. `map_d` combines with any diffuse alpha using a common mapping. The adapter uses blending for dissolve. `Ni` supplies IOR. Legacy `illum` reflection and refraction and `Tf` filtering lack equivalent transport in this adapter. |
| [PBRT v4](../engine/assets/pbrt.cpp) | Convert supported diffuse, conductor, dielectric, coated, diffuse-transmission and hair inputs to native parameters. Image maps take linear or sRGB encoding. The adapter defaults PNG to sRGB and other formats to linear. It supports a subset of UV texture expressions. | Shape `alpha` becomes native opacity or packed base alpha using native coverage behavior. The shape owns coverage even when several shapes share one named BSDF. Dielectric interfaces and supported media map separately. |
| Standalone images and PBRT `plymesh` | A standalone image supplies pixels. The selected asset interpretation and material binding supply the role. PLY in this import path supplies geometry attributes. | The enclosing PBRT shape supplies material and alpha for `plymesh`. |

Core channel semantics follow the [glTF 2.0 material specification](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#materials).
The current [glTF extension dispatch](../engine/assets/gltf.cpp) applies factors
through the following [native bindings](../engine/renderer/materials/material-layers.slang).

| Extension input | Native texture interpretation |
| --- | --- |
| Specular, coat and sheen | Specular strength A and sRGB color RGB. Coat weight R, roughness G and linear normal RGB with its own scale. Sheen color sRGB RGB and roughness A. |
| Transmission and volume | Specular transmission R and thickness G. Diffuse transmission strength A and sRGB color RGB. Attenuation properties, IOR and dispersion are scalar or color parameters. |
| Iridescence and anisotropy | Film weight R and normalized thickness G mapped between the supplied bounds in nm. Decode anisotropy direction from RG into `[-1, 1]` and read strength from B. |
| Retroreflection and scatter | Retroreflection R, scatter strength A and sRGB multiscatter color RGB. |
| Legacy specular-glossiness | sRGB specular RGB with linear glossiness A. Apply the glossiness factor before taking the complement for roughness. |

Unlit and emissive strength also have native translations. A required unknown
extension fails import. An optional unknown `KHR_materials_*` extension warns
and uses the supported inputs. [Materials](MATERIALS.md) defines evaluation.

For PBRT isotropic input `r`, native perceptual roughness is `r^(1/4)` with
`remaproughness` enabled and `sqrt(r)` with it disabled. This matches the GGX
width because native roughness is squared. The adapter reduces U and V to
their geometric mean before conversion, losing anisotropy. Coated materials
use native clearcoat and spectral values generally reduce to native RGB.
Measured, mixed and subsurface BSDFs are unsupported. PBRT material
`displacement` becomes metric bump. Shape displacement needs baked geometry.
See the [PBRT v4 input format](https://pbrt.org/fileformat-v4#materials) and
[microfacet implementation](https://pbr-book.org/4ed/Reflection_Models/Roughness_Using_Microfacet_Theory).

## Coordinates and normal direction

Conversion preserves the source sample location and shading direction in the
native basis. Track winding, UV origin, chart and transform, tangent sign and
signed normal components. The native bitangent is `B = tangent.w × cross(N, T)`.
With identity mapping and normal scale one, the decoded local `(x, y, z)`
points along `normalize(xT + yB + zN)`. If the basis changes, convert the
frame, the vector or both as the source requires to preserve this direction.

| Source | Current coordinates and normal conversion | Boundary to check |
| --- | --- | --- |
| glTF and GLB | UVs already use an upper-left origin. `KHR_texture_transform` supplies scale, rotation, offset and an optional UV-set override. Authored tangent XYZ is reflected with the basis and W changes sign. Missing tangent frames are generated with MikkTSpace, using the base normal map's UV set where present. | Preserve sampler addressing and filtering, texture lookup and world-space tilt on UV0 and UV1. Check authored and generated tangents, separate coat charts, negative scale and differing address modes. |
| Blender | The stream flips V and supplies evaluated corner normals and up to two UV charts. The shared decoder generates tangents. Reflect tangent Y once for direct maps and tangent-space bakes. | The Normal Map node specifies the frame. The image vector specifies lookup coordinates. Check both against [Cycles and analytic directions](../tools/validation/blender_normals.py). Projected textures and shared bakes need their own checks. |
| FBX | Apply supported named UV sets and two-dimensional affine maps before V inversion. Generate tangents from the selected native UV chart and invert green on authored normal maps. Height fallback uses texture-space finite differences. | At most two distinct mappings per material. A missing named UV can use the only available set. Ambiguous mappings can omit the affected bindings. The adapter rejects base and coat normal maps on different native charts and unsupported 3D projections. |
| OBJ and MTL | Apply supported map offset and scale before V inversion, with clamp or repeat addressing. Generate tangents and invert green for `norm`. `bump` and its aliases become a normal map using finite differences. | At most two distinct transforms per material. Packed maps need a common transform and addressing. A material that declares both `norm` and `bump` is rejected. Verify emitted normal direction for mirrored charts and texture scales. |
| PBRT v4 | Convert V and keep supported UV scale and offset in the binding. The adapter derives tangents from mesh UVs and binds `normalmap` directly as linear data. | PBRT evaluates `normalmap` in a frame built from its source U tangent and shading normal. The native mesh frame derives its sign from the converted UV chart. Validate both a regular and a mirrored chart before claiming green-axis equivalence. |

For glTF, apply scale, rotation and offset in that order before addressing.
For PBRT source mapping `v' = sv × v + dv`, the corresponding native lookup
on `v_native = 1 - v` is `sv × v_native + 1 - sv - dv`. Verify lookup and
shading direction independently.
[KHR_texture_transform](https://raw.githubusercontent.com/KhronosGroup/glTF/main/extensions/2.0/Khronos/KHR_texture_transform/README.md) ·
[Blender Normal Map node](https://docs.blender.org/manual/en/5.2/render/shader_nodes/displacement/normal_map.html) ·
[PBRT source normal-frame evaluation](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/materials.h)

For a Blender tangent map, reversing V reverses the bitangent relative to
the converted source frame. To preserve the direction, express the same
normal as `(x, −y, z)` in that frame. In linear RGBA8 the native green code
is `255 − G`. Preserve R, signed Z and alpha. Keep the managed original
unchanged. A mirrored chart already determines the original frame sign.
Applying another correction for that mirror would reverse the tilt again.

A Blender image transform can move a lookup while leaving the Normal Map
frame fixed. Native transformed normal bindings can also rotate the frame.
When the two operations differ, evaluate the source normal and re-express
it in the bake chart. Likewise, halfway between a flat surface and a unit
direction `(0,0.6,0.8)`, a Cycles strength of 0.5 produces a direction
parallel to `(0,0.3,0.9)`. Native XY scale 0.5 gives `(0,0.3,0.8)`.
Bake the former with unit native scale. Report the scope of any bake and
any omission. These conversions apply specifically to the Blender bridge.

## Inexact and unsupported conversion

- A Blender bake applies to the recorded frame, geometry or reference plane,
  coordinate domain, resolution and image encoding. Ray-dependent closures
  may select a branch. Procedural, animated and per-instance parity remain open.
- PBRT procedural expressions, filter or anisotropy requests and shape coverage
  can reduce to native sampling and coverage. Shape alpha is independent of
  base image alpha. Independent U and V roughness, spectral transport and exact
  coated transport require separate representation decisions.
- FBX layered or procedural outputs, maps from unrecognized shader inputs and
  exporter-specific normal conventions require explicit translation, a bake or
  a reported unsupported result. Legacy MTL and FBX use shading approximations.
- Converting between cutout, fractional coverage, decals and transmission
  requires source semantics or an author choice. Resolve mixed normal encodings,
  unsupported UV sets, incompatible mappings and ambiguous dependencies before
  publishing a claim of source equivalence.

## Independent import fixtures

Qualify against the source file, an independent evaluator or a handmade numeric
expectation. Start with an uncompressed base mip at known precision, sampled
at the texel center. Compare roles, dependencies, texels, sampled values and
world-space shading normals. Qualify filtering and compression using
[Textures](TEXTURES.md). Exercise save, reopen and reimport for persistence claims.

| Fixture | Independent expectation |
| --- | --- |
| Shared asymmetric RGBA | Use distinct channel codes and share bytes across sRGB and numeric bindings. At code 128 the raw normalized value is `128/255`, while sRGB RGB gives approximately `0.215861` before factors. Alpha remains linear. Detect role swaps, double transfer and RGB loss at zero alpha. |
| Distinct UV charts and signed tilt | Use a neutral reference and a constant local `(0, 0.6, 0.8)` on known tangent frames. Compute the expected native direction from source geometry, including a mirrored chart, negative instance scale and alternate UV set. A green sign error yields a `73.74°` angular difference in the identity control. Include an asymmetric image under rotation, scale and offset to detect sampling the wrong location. |
| Roughness and coverage | Choose independent G and B, a nonunit factor, a glossiness complement and a PBRT `remaproughness` pair. Check coverage below, at and above the cutoff, plus opaque and blended uses of the same pixels. Check raster, shadow and ray outcomes separately. For PBRT compare shape alpha values before comparing stochastic source coverage with native blending. |
| Reimport and repair | Use an external image, an embedded image shared by two bindings, a local override and a reordered material list. Check stable IDs and saved dependencies with the originals unavailable. Restore them and reimport with a missing, corrupt or incompatible input. Check diagnostics, the retained override and recovery of the previous revision. |

Existing probes exercise selected behavior for
[glTF](../tests/native/assets/gltf_import.cpp), [OBJ](../tests/native/assets/obj_import.cpp),
[FBX](../tests/native/assets/fbx_import.cpp), [PBRT](../tests/native/assets/pbrt_import.cpp)
and [Blender](../tests/workflows/blender_shading_probe.py).
The [texture audit](../tools/validation/import_texture_audit.py) helps identify
source and product mismatches. Byte and binding agreement establish those
quantities alone. Imported scenes with unqualified normal direction, filtering,
coverage or scattering remain stress inputs for those quantities.
