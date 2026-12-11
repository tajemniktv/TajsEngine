# Graphics

[Engine](../README.md)

[Graphics](../../../engine/graphics/) owns the D3D12 device, resource allocation
and descriptors, command recording and submission, synchronization, and native
presentation. A host owns its surface; Graphics honors the submission and fence
lifetimes associated with that surface. Retire a resource after its last use,
not just because a view has been resized or removed.

Renderer decides which techniques and image products a view needs. Graphics
provides GPU primitives and the presentation adapter; it has no authority over
authored entities, render settings, or simulation ticks. Native shader loading
belongs here; technique shaders stay with their renderer owner.

For WARP devices, Graphics loads the packaged software renderer by absolute
path before initializing D3D12. It keeps the module loaded for the process
lifetime and reports the observed runtime. Windows WARP remains available when
the system rejects the package.

[Presentation and frame generation reference](../../reference/frame-generation.md)
