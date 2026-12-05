# Author materials

Select a box, column, or imported mesh to edit its material directly in **Details**. **Surface** edits the base factors, **Optics** edits reflection and transmission, and **Textures** edits the image bindings. Edits apply to the viewport, are undoable, and are saved with the scene.

- **Base color** uses an sRGB picker. Its linear RGB value multiplies the base-color texture.
- **Roughness** and **Metallic** are factors from 0 to 1. The packed metallic/roughness map supplies roughness from green and metallic from blue.
- **Mask cutoff** enables cutout coverage when it is greater than zero. The renderer compares the cutoff with the product of **Mask opacity** and the base-color texture's alpha. Use zero cutoff for opaque coverage or when authoring optical transmission.
- **Normal map scale** controls tangent-space detail. **Occlusion weight** controls the contribution of the occlusion texture's red channel to raster ambient lighting.
- **Emission** stores scene-linear RGB in cd/m² and multiplies the emission map. **Double-sided** controls back-face visibility on imported meshes.

Base-color and emission maps are sampled as sRGB. Metallic/roughness, occlusion, and normal maps use linear data. Choose PNG or JPEG. Boxes map each face across UV0. Columns wrap the side around UV0 and use planar maps on the caps. Imported meshes use their authored UVs. Replacing an imported texture preserves its UV and address modes when it already has a binding.

The imported asset is the source for inherited values. Each placed instance can override a property or clear an inherited texture independently. Reimport updates the inherited values. Use **Reset overrides** to restore one property or all of them. For boxes and columns this restores the native defaults. Images assigned in the editor remain external files, so keep them alongside the scene or at their referenced paths.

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

Raster lighting uses the shared reflective BSDF and an environment preview for optical transmission. It estimates volume thickness from the authored value, thickness texture, and instance scale. Path Reference samples GGX visible normals and traces rough transmission through the scene. Positive thickness selects a closed volume, so use closed and properly nested meshes. Reference absorption uses actual travel distance in world meters. Punctual-light visibility uses straight shadow segments, so it cannot connect caustic paths through glass.

The importer accepts opaque and cutout coverage, two UV channels, and PNG/JPEG glTF images. The current scope leaves alpha-blended coverage, texture transforms, anisotropy, and iridescence outside the native optical pipeline. Unsupported required rendering extensions produce an import error. Optional extensions can use the glTF base material.

For comparison captures, use MetalRoughSpheresNoTextures for the core model and CompareIor, SpecularTest, CompareClearcoat, SheenTestGrid, TransmissionTest, CompareVolume, CompareDispersion, and UnlitTest for extensions. DiffuseTransmissionTest needs an opaque subset for the current importer because the original includes blended labels and requires punctual-light import. [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea)

## Lab scenes

| Scene | What to compare |
| --- | --- |
| `material-studio` | Compare adjacent paint and cloth samples to isolate coat and sheen. The front row compares low, default, and high IOR with a tinted-specular sample under the same lights. |
| `transmission-lab` | Select **Path Reference** and look at the striped targets through a thin sheet, clear volume, absorbing glass, dispersive glass, and diffuse transmission sheet. Switch to **Final lighting** to compare the raster approximation. |
| `material-checks` | The unlit cards give a known scene-linear input. Path Reference should show RGB `(0.25, 0.5, 1)` on the center card through 2 m of glass, with unit radiance on the outer controls. The renderer test checks these values using this bundled scene. |
| `courtyard` | Compare the absorbing pool water in Path Reference with the raster preview. The stone and coated trim show how the same controls work in a scene with varied materials. |

## Scene format

The same fields are available on authored geometry lines in `.scene` files. Existing primitive `surface ROUGHNESS METALLIC` and imported factor options still load. Additional fields include `emission R G B`, `opacity VALUE`, `alpha_cutoff VALUE`, `normal_scale VALUE`, `occlusion_strength VALUE`, and `double_sided 0|1` for imported meshes.

```text
box 0 0.5 0  1 1 1  1 1 1  "Checker" surface 0.4 0 base_color_texture "textures/checker.png" 0 repeat repeat
```

Texture options include `base_color_texture`, `metallic_roughness_texture`, `normal_texture`, `occlusion_texture`, and `emissive_texture`. Optical bindings follow the same syntax, such as `specular_texture`, `coat_normal_texture`, `sheen_color_texture`, and `transmission_texture`. Each takes a quoted path, UV channel, and U/V address modes (`repeat`, `clamp`, or `mirror`). An imported instance can specify `none` to explicitly clear a texture from the source.
