# TajsEngine cgltf changes

The repository carries cgltf 1.15 under the existing MIT license. Its upstream
tag is `v1.15`, commit `bbeb5b0b070ddacddac6852fb72143eb68454937`, at
https://github.com/jkuhlmann/cgltf. TajsEngine's preexisting formatting is
preserved; the semantic patch below is applied to that existing header.

The Draco pointer-fixup loop is intentionally removed. Values in
`KHR_draco_mesh_compression.attributes` are unique identifiers inside the Draco
stream; they are not indices into the glTF accessor array. Upstream 1.15 bounds
checked these values as accessor indices, rejecting valid compressed assets when
an attribute identifier exceeded the accessor count.

The values retain cgltf's parsed `CGLTF_PTRINDEX` representation (integer ID plus
one stored in `cgltf_attribute.data`). TajsEngine's Draco adapter decodes this
representation only for the compression extension. Ordinary primitive attribute
accessors retain upstream pointer fixup and validation. The importer test uses a
Draco stream with attribute ID 42 and fewer accessors to cover this distinction.
