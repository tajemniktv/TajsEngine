# Author materials

Select a box, column, or imported mesh and open **Details → Edit material**. **Surface** edits the factors, and **Textures** edits the image bindings. Edits apply to the viewport, are undoable, and are saved with the scene.

- **Base color** uses an sRGB picker. Its linear RGB value multiplies the base-color texture.
- **Roughness** and **Metallic** are factors from 0 to 1. The packed metallic/roughness map supplies roughness from green and metallic from blue.
- **Mask cutoff** enables cutout coverage when it is greater than zero. The renderer compares the cutoff with the product of **Mask opacity** and the base-color texture's alpha. Use zero cutoff for opaque surfaces. Blended transparency and glass need separate shading models.
- **Normal map scale** controls tangent-space detail. **Occlusion weight** controls the contribution of the occlusion texture's red channel to raster ambient lighting.
- **Emission** stores scene-linear RGB in cd/m² and multiplies the emission map. **Double-sided** controls back-face visibility on imported meshes.

Base-color and emission maps are sampled as sRGB. Metallic/roughness, occlusion, and normal maps use linear data. Choose PNG or JPEG. Boxes map each face across UV0. Columns wrap the side around UV0 and use planar maps on the caps. Imported meshes use their authored UVs. Replacing an imported texture preserves its UV and address modes when it already has a binding.

The imported asset is the source for inherited values. Each placed instance can override a property or clear an inherited texture independently. Reimport updates the inherited values. Use **Reset overrides** to restore one property or all of them. For boxes and columns this restores the native defaults. Images assigned in the editor remain external files, so keep them alongside the scene or at their referenced paths.

## Scene format

The same fields are available on authored geometry lines in `.scene` files. Existing primitive `surface ROUGHNESS METALLIC` and imported factor options still load. Additional fields include `emission R G B`, `opacity VALUE`, `alpha_cutoff VALUE`, `normal_scale VALUE`, `occlusion_strength VALUE`, and `double_sided 0|1` for imported meshes.

```text
box 0 0.5 0  1 1 1  1 1 1  "Checker" surface 0.4 0 base_color_texture "textures/checker.png" 0 repeat repeat
```

Texture options are `base_color_texture`, `metallic_roughness_texture`, `normal_texture`, `occlusion_texture`, and `emissive_texture`. Each takes a quoted path, UV channel, and U/V address modes (`repeat`, `clamp`, or `mirror`). An imported instance can specify `none` to explicitly clear a texture from the source.
