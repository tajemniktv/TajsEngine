# Static FBX workshop fixture

`Workshop.fbx` is original, hand-authored ASCII FBX test data. Its texture is also
original TajsEngine test data, shared in content with the OBJ fixture. These files
may be used and modified under the repository's license.

The file declares centimeters and Y-up coordinates. Two nodes instance one
two-material mesh. One node rotates about an offset pivot and has a geometric
translation that must affect its mesh without moving its child marker. A small
animation-stack declaration exercises the explicit static-import diagnostic.
The material has a relative TGA dependency and non-unit opacity.

The importer tests also derive axis conversion, missing-normal, embedded-image,
per-instance-material, malformed-index, and missing-dependency cases from this
fixture. It is not an animation or skinning-support example.
