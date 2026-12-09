# Original FBX fixtures

`Workshop.fbx` is original, hand-authored ASCII FBX test data. Its texture is also
original TajsEngine test data, shared in content with the OBJ fixture. These files
may be used and modified under the repository's license.

The file declares centimeters and Y-up coordinates. Two nodes instance one
two-material mesh. One node rotates about an offset pivot and has a geometric
translation that must affect its mesh without moving its child marker. A small
animation-stack declaration exercises creation of an empty native source clip.
The material has a relative TGA dependency and non-unit opacity.

The importer tests also derive axis conversion, missing-normal, embedded-image,
per-instance-material, malformed-index, and missing-dependency cases from this
fixture.

`Rig.fbx` is original, hand-authored ASCII FBX test data under the same license.
It contains two animation stacks, one starting at source time 2 seconds, a mesh
with a geometric translation, two joint clusters, an unweighted vertex, and a
progressive blend-shape channel with half/full targets and a nonzero rest value.
The second take drives negative shape weights. Import tests derive an additional
case with a stepped curve, a negative take start and six influences, including
multiple inverse-bind clusters referencing the same bone. Native posed world
positions are checked against ufbx's independent scene evaluator; the project
test saves and reopens the rig with all original source files unavailable.
