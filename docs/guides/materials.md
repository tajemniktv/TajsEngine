# Author materials

Open the assigned Material or Material Instance from a mesh placement's Details, or activate it in Content. **Surface** edits the base factors, coverage and height detail; **Optics** edits layered reflection and transmission. **Thin film** exposes iridescence, and **Reflection** exposes anisotropy and retroreflection. Texture bindings appear next to their related parameters. Edits update dependent previews, participate in project undo, and save in native asset documents. A placement can keep the shared mesh material or assign its own Material Instance.

New primitives share a neutral default Material: linear base color `(0.5, 0.5, 0.5)`, roughness `0.5`, metallic `0`, and opaque coverage. The default has a stable asset ID within each project. Renaming or editing it does not create another default when the next primitive is added.

- **Base color** opens linear RGB entry and shows a display-space swatch. Its linear RGB value multiplies the base-color texture.
- **Roughness** and **Metallic** are factors from 0 to 1. The packed metallic/roughness map supplies roughness from green and metallic from blue.
- **Alpha blend** enables fractional coverage. **Opacity** multiplies the base-color texture's alpha. The opacity field is active when blending or a nonzero mask cutoff uses it; disabling both retains the value without affecting opaque rendering.
- **Mask cutoff** enables cutout coverage when greater than zero. Camera, shadow, software-ray, and editor picking paths evaluate base-level texture coverage. Opaque materials with a zero cutoff ignore opacity, including imported glTF `OPAQUE` materials.
- **Normal map scale** controls tangent-space detail. **Occlusion weight** controls the contribution of the occlusion texture's red channel to raster ambient lighting.
- **Bump height** gives the signed height in metres per unit of the **Height map** red channel. The map changes shading normals; its default scale is 1 m and an unassigned map has no effect.
- **Emission** stores scene-linear RGB in cd/m² and multiplies the emission map and separate **Emission strength** factor. glTF emissive factor and emissive strength remain independently animatable, including from zero. **Double-sided** controls back-face visibility on imported meshes.

With Texture **Color space** set to **Automatic**, ordinary base-color and emission maps are sampled as sRGB; metallic/roughness, occlusion, normal and height maps use linear data. HDR containers retain their scene-linear values. Explicit **sRGB** or **Linear** settings override the role default for ordinary images. PNG, JPEG, TIFF, BMP, TGA, WebP, Basis ETC1S/UASTC KTX2, supported 2D DDS, EXR, Radiance HDR and PFM images can become native Texture assets. Float material uploads preserve HDR range instead of using the clamped editor thumbnail pixels.

DDS support covers BC1 through BC5 UNORM and common uncompressed layouts; BC6H, BC7, arrays, and cubemaps remain unsupported as DDS inputs. Native derived texture products separately support BC1, BC3, BC5 and BC7 compression. BC5 preserves two-channel data and reconstructs normal Z only for normal-map bindings. Every engine primitive supplies UVs and tangent frames. Imported meshes retain their authored UV channels, binding transforms, minification/magnification filters and mip selection.

Material Instances inherit their parent before applying sparse overrides. A texture binding can inherit, replace, or explicitly clear its parent reference. Reimport preserves authored material edits and durable material-slot assignments when source identities match. Imported pixels are stored in project-owned bulk, so reopening a saved project does not require the original external image files. Source locators and optional managed copies are retained for reimport.

## Height and normal mapping

Assign a linear numeric Texture to **Height map** and set **Bump height** to its physical scale. Values such as `2 mm`, `0.025 m`, or `-1 cm` are accepted. In native material documents these controls are `bump_texture` and `bump_scale_m`; the height function is `h = bump_scale_m * texture.r`. Positive height follows the authored surface normal. Viewing a double-sided surface from behind reverses the resulting shading normal without reversing the physical height field. Floating-point PFM and EXR textures preserve signed height values; ordinary UNORM images retain their encoded numeric range. Automatic color interpretation uses linear data for this binding.

The renderer derives world-space surface distances from the triangle and the selected UV channel. A height of 2 mm remains 2 mm when an instance is scaled, its UVs are stretched, or its image transform is rotated or mirrored. Both UV channels and the binding's offset, scale, rotation, and independent address modes are supported. A missing map, zero height scale, or degenerate UV mapping retains the authored shading normal.

Raster, VisBuffer reconstruction, software primary rays, and traced secondary surfaces share the same bump evaluation. For the shading surface `p'(u,v) = p(u,v) + h(u,v)n(u,v)`, its tangents include both the height gradient and the change of the smooth normal:

```text
dp'/du = dp/du + (dh/du)n + h(dn/du)
dp'/dv = dp/dv + (dh/dv)n + h(dn/dv)
```

Here `dp/du` and `dp/dv` carry metres per transformed image coordinate, rather than unit tangent lengths. Normal derivatives account for normalization and facing. Smooth shading uses a tangent frame projected onto the interpolated normal, so a flat height field on a planar surface does not replace authored smooth normals with a triangle face normal. This follows the displacement differential construction described in [PBRT's material implementation](https://www.pbr-book.org/4ed/Textures_and_Materials/Material_Interface_and_Implementations).

Height gradients use centered samples one base-level texel apart on either side, with the binding's magnification filter and address modes. This deterministic rule is shared by raster and rays. It does not currently select a coarser height mip from a ray footprint; fine height detail can therefore alias under strong minification.

If both maps are authored, bump first establishes the surface frame and the tangent-space **Normal map** applies on top. The supplied mesh tangent remains the normal map's reference axis and is projected onto the bumped normal. The independent **Coat normal map** also starts from the bumped surface, rather than inheriting the base normal map's detail. PBRT material import treats PBRT's `normalmap` and `displacement` declarations as alternatives and reports their simultaneous use.

Bump affects shading only. Vertices, silhouettes, depth, ray intersections, shadow occlusion, picking, and collision retain the original mesh. It is disabled on point/line primitives and meshes whose shading mode disables surface normal maps. Shape tessellation and geometric displacement are separate features.

The `renderer.bump_mapping` regression exercises signed native storage and inherited overrides, physical scale under nonuniform instance transforms, transformed UV1, two-sided facing, curvature terms, degenerate mappings, and normal-map layering against analytic normals in all three camera surface providers.

## Transparent and refractive layers

Blended and optically transmissive sections are ordered from far to near and composed in scene-linear light after opaque lighting and reflections. They retain depth testing against opaque geometry and write the nearest covered entity ID. Zero-opacity fragments contribute neither radiance nor IDs. The editor's CPU picker continues through fully transparent fragments and cutout holes, including multiple triangles inside one mesh.

Refraction samples a separate opaque scene-color image, using authored slab thickness, normal, IOR, roughness, absorption, and RGB dispersion. The central sample falls back to the original pixel if the projected exit is outside the image or occluded by foreground opaque geometry. Additional roughness taps have the screen-space limits described in the [renderer port](../reference/renderer-port.md#coverage-ordered-layers-and-refraction). Layer coverage marks reactive pixels so TAA rejects incompatible old color when layers move.

This is section-sorted raster transparency and screen-space slab refraction. Intersecting transparent sections and multiple refractive volumes do not receive exact per-pixel depth sorting or recursive screen refraction. Path Reference traces scene geometry for optical transport and remains the comparison path for nested media. Index-of-refraction `1` has zero interface reflection at every angle; IOR `0` retains glTF compatibility reflectance and stays in opaque camera batches unless alpha blending is independently enabled.

## Optics and glTF

The metallic/roughness material supports the following glTF extensions. Native factors and texture bindings are also available through the editor and saved scene options.

| Extension | Native controls and texture channels |
| --- | --- |
| `KHR_materials_ior` | Index of refraction. The default is 1.5. Zero selects the glTF legacy reflectance mode. |
| `KHR_materials_specular` | Specular strength times map alpha, and linear color times an sRGB color map. |
| `KHR_materials_clearcoat` | Coat amount from red, coat roughness from green, and an independent tangent-space normal map. |
| `KHR_materials_sheen` | Linear sheen color times an sRGB map, and roughness times map alpha. |
| `KHR_materials_transmission` | Optical transmission times map red. The metallic fraction remains reflective. |
| `KHR_materials_volume` | Thickness times map green for the raster slab, attenuation color, and attenuation distance in meters. Zero attenuation distance represents infinite distance in native scenes. |
| `KHR_materials_diffuse_transmission` | Diffuse transmission times map alpha, and linear color times an sRGB map. |
| `KHR_materials_dispersion` | Dispersion for closed reference volumes, sampled using RGB indices of refraction. |
| `KHR_materials_unlit` | Displays base color without scene lighting. |
| `KHR_materials_emissive_strength` | Imported strength multiplies the native linear emission. |
| `KHR_materials_iridescence` | Thin-film factor from red, thickness from green between authored minimum/maximum nanometres, and film IOR. |
| `KHR_materials_anisotropy` | Anisotropic GGX strength and rotation; map RG gives tangent direction and blue scales strength. |
| `KHR_materials_pbrSpecularGlossiness` | Native diffuse and measured RGB specular factors; specular map RGB and linear glossiness alpha retain the source workflow. |
| `KHR_materials_retroreflection` | Retroreflection strength times map red. |
| `KHR_materials_scatter` | Scatter strength times map alpha, scattering color, and phase anisotropy. |

Raster lighting uses the shared reflective BSDF and the slab approximation above for optical transmission. It estimates volume thickness from the authored value, thickness texture, and instance scale. Path Reference samples GGX visible normals and traces rough transmission through the scene. Positive thickness selects a closed volume, so use closed and properly nested meshes. Reference absorption uses actual travel distance in world meters. Punctual-light visibility uses straight shadow segments, so it cannot connect caustic paths through glass.

The glTF importer accepts opaque, cutout, and blended coverage, two UV channels, PNG/JPEG images, Basis KTX2 and WebP. `KHR_texture_transform` retains per-binding offset, scale, rotation and UV-set selection. Anisotropy and iridescence are evaluated by the shared native BSDF. Material variants retain named per-primitive assignments, and supported animation pointers update native factors and texture transforms. Software rays use deterministic stochastic alpha coverage for blended materials. Unsupported required rendering extensions produce an import error; unsupported optional material extensions produce a warning and retain the supported material inputs. Supported input does not by itself establish rendered agreement with every source reference; see the [import validation scope](../reference/asset-import-formats.md#gltf-20-and-glb).

For comparison captures, use MetalRoughSpheresNoTextures for the core model and CompareIor, SpecularTest, CompareClearcoat, SheenTestGrid, TransmissionTest, CompareVolume, CompareDispersion, and UnlitTest for extensions. `KHR_lights_punctual` imports directional, point and spot lights into native light components, including source intensities and spot cones. [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea)

## Lab levels

| Level | What to compare |
| --- | --- |
| `MaterialStudio.tlevel` | Compare adjacent paint and cloth samples to isolate coat and sheen. The front row compares low, default, and high IOR with a tinted-specular sample under the same lights. |
| `TransmissionLab.tlevel` | Select **Path Reference** and look at the striped targets through a thin sheet, clear volume, absorbing glass, dispersive glass, and diffuse transmission sheet. Switch to **Final lighting** to compare the raster approximation. |
| `MaterialChecks.tlevel` | The unlit cards give a known scene-linear input. Path Reference should show RGB `(0.25, 0.5, 1)` on the center card through 2 m of glass, with unit radiance on the outer controls. The renderer test checks these values using the Lab level. |
| `Courtyard.tlevel` | Compare the absorbing pool water in Path Reference with the raster preview. The stone and coated trim show how the same controls work in a scene with varied materials. |

## Material files

Material and Material Instance `.tasset` files store their authored settings independently from mesh geometry and level placement. A texture binding records a Texture asset ID, a UV channel, U/V address modes (`repeat`, `clamp`, or `mirror`), its UV transform and sampler filters. A Material Instance can inherit a binding or explicitly clear it. [Asset ownership and inheritance](asset-authoring.md#ownership-and-inheritance)
