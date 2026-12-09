# Wavefront workshop fixture

These small OBJ, MTL, and TGA files are original TajsEngine test data. They may be
used and modified under the repository's license. No external model or texture
was copied.

Import `Workshop.obj` in the Content Browser. It produces a linked Composition,
two Static Mesh assets (`Panel` and `Corner`), shared Material assets, source
textures, and derived textures for opacity, metal/roughness, and bump mapping.
The panel is deliberately concave. The corner shares a smoothing group across
two material slots and a UV seam. `Painted` uses blended opacity and a separately
scaled bump UV set. Units are meters, with right-handed Y-up source coordinates.

The fixtures exercise import and persistence behavior; they are not a material
calibration reference. Legacy MTL Phong values require a GGX approximation.
