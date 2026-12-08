# Author materials

Open the assigned Material or Material Instance from a mesh placement's Details, or activate it in Content. **Surface** edits the base factors and coverage; **Optics** edits reflection and transmission. Texture bindings appear next to their related parameters. Edits update dependent previews, participate in project undo, and save in native asset documents. A placement can keep the shared mesh material or assign its own Material Instance.

New primitives share a neutral default Material: linear base color `(0.5, 0.5, 0.5)`, roughness `0.5`, metallic `0`, and opaque coverage. The default has a stable asset ID within each project. Renaming or editing it does not create another default when the next primitive is added.

- **Base color** opens linear RGB entry and shows a display-space swatch. Its linear RGB value multiplies the base-color texture.
- **Roughness** and **Metallic** are factors from 0 to 1. The packed metallic/roughness map supplies roughness from green and metallic from blue.
- **Alpha blend** enables fractional coverage. **Opacity** multiplies the base-color texture's alpha. The opacity field is active when blending or a nonzero mask cutoff uses it; disabling both retains the value without affecting opaque rendering.
- **Mask cutoff** enables cutout coverage when greater than zero. Camera, shadow, software-ray, and editor picking paths evaluate base-level texture coverage. Opaque materials with a zero cutoff ignore opacity, including imported glTF `OPAQUE` materials.
- **Normal map scale** controls tangent-space detail. **Occlusion weight** controls the contribution of the occlusion texture's red channel to raster ambient lighting.
- **Emission** stores scene-linear RGB in cd/m² and multiplies the emission map. **Double-sided** controls back-face visibility on imported meshes.

With Texture **Color space** set to **Automatic**, base-color and emission maps are sampled as sRGB; metallic/roughness, occlusion, and normal maps use linear data. Explicit **sRGB** or **Linear** settings override that role default. PNG, JPEG, TGA, and supported 2D DDS images can become native Texture assets. DDS support covers BC1 through BC5 UNORM and common uncompressed layouts; BC6H, BC7, arrays, and cubemaps are rejected. BC5 preserves two-channel data and reconstructs normal Z only when interpreted as a normal map. Every engine primitive supplies UVs and tangent frames. Imported meshes retain their authored UV channels.

Material Instances inherit their parent before applying sparse overrides. A texture binding can inherit, replace, or explicitly clear its parent reference. Reimport preserves authored material edits and durable material-slot assignments when source identities match. Imported pixels are stored in project-owned bulk, so reopening a saved project does not require the original external image files. Source locators and optional managed copies are retained for reimport.

## Transparent and refractive layers

Blended and optically transmissive sections are ordered from far to near and composed in scene-linear light after opaque lighting and reflections. They retain depth testing against opaque geometry and write the nearest covered entity ID. Zero-opacity fragments contribute neither radiance nor IDs. The editor's CPU picker continues through fully transparent fragments and cutout holes, including multiple triangles inside one mesh.

Refraction samples a separate opaque scene-color image, using authored slab thickness, normal, IOR, roughness, absorption, and RGB dispersion. The central sample falls back to the original pixel if the projected exit is outside the image or occluded by foreground opaque geometry. Additional roughness taps have the screen-space limits described in the [renderer port](renderer-port.md#coverage-ordered-layers-and-refraction). Layer coverage marks reactive pixels so TAA rejects incompatible old color when layers move.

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

Raster lighting uses the shared reflective BSDF and the slab approximation above for optical transmission. It estimates volume thickness from the authored value, thickness texture, and instance scale. Path Reference samples GGX visible normals and traces rough transmission through the scene. Positive thickness selects a closed volume, so use closed and properly nested meshes. Reference absorption uses actual travel distance in world meters. Punctual-light visibility uses straight shadow segments, so it cannot connect caustic paths through glass.

The glTF importer accepts opaque, cutout, and blended coverage, two UV channels, and PNG/JPEG images. Software rays use deterministic stochastic alpha coverage for blended materials. glTF texture transforms, anisotropy, and iridescence remain outside the native optical pipeline. Unsupported required rendering extensions produce an import error. Optional extensions can use the glTF base material.

For comparison captures, use MetalRoughSpheresNoTextures for the core model and CompareIor, SpecularTest, CompareClearcoat, SheenTestGrid, TransmissionTest, CompareVolume, CompareDispersion, and UnlitTest for extensions. glTF punctual-light import remains separate from material support; a fixture requiring that extension needs native lights or an explicit adapted fixture. [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea)

## Lab levels

| Level | What to compare |
| --- | --- |
| `MaterialStudio.tlevel` | Compare adjacent paint and cloth samples to isolate coat and sheen. The front row compares low, default, and high IOR with a tinted-specular sample under the same lights. |
| `TransmissionLab.tlevel` | Select **Path Reference** and look at the striped targets through a thin sheet, clear volume, absorbing glass, dispersive glass, and diffuse transmission sheet. Switch to **Final lighting** to compare the raster approximation. |
| `MaterialChecks.tlevel` | The unlit cards give a known scene-linear input. Path Reference should show RGB `(0.25, 0.5, 1)` on the center card through 2 m of glass, with unit radiance on the outer controls. The renderer test checks these values using the Lab level. |
| `Courtyard.tlevel` | Compare the absorbing pool water in Path Reference with the raster preview. The stone and coated trim show how the same controls work in a scene with varied materials. |

## Material files

Material and Material Instance `.tasset` files store their authored settings independently from mesh geometry and level placement. A texture binding records a Texture asset ID, a UV channel, and U/V address modes (`repeat`, `clamp`, or `mirror`). A Material Instance can inherit a binding or explicitly clear it. [Asset ownership and inheritance](asset-authoring.md#ownership-and-inheritance)
