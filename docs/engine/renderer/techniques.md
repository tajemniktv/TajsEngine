# Techniques and shared data

[Renderer](README.md)

Geometry and visibility own camera surface products. Primary visibility and
light transport are separate choices: compatible producers supply shading,
coverage, identity, and motion without sharing an internal geometry layout.
Materials own surface evaluation; Assets owns authored material data and texture
meaning. Emitters, shadow visibility, indirect lighting, and reflections
consume those products according to the selected frame plan.

Ray acceleration and traversal are query services within Renderer, not a second
world or the path integrator. Reference transport and hybrid lighting can use
common scene data while remaining distinct techniques. Reconstruction owns
temporal sampling and denoising; post-processing owns display mapping.
Technique shaders live alongside their C++ owner.

[Renderer implementation](../../reference/renderer-port.md) ·
[Visibility](../../reference/visibility-pipeline.md) ·
[Optical transport](../../reference/pbrt-transport.md)
