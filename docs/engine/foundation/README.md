# Foundation

[Engine](../README.md)

[Core](../../../engine/core/) supplies value types, input events, image data and
portable utilities. Product rules do not belong in Core. The
[platform layer](../../../engine/platform/) adapts native windows and input,
system codecs, file locking, recovery journals and diagnostic facilities. It
provides these mechanisms without deciding which document to save, which
command to invoke, or which render pass to run.

Subsystem-specific allocation and asynchronous work remain with their current
owners. A shared CPU task scheduler or allocator policy is a future design
decision, not a dependency assumed by the current architecture; GPU queues
and GPU allocations are [Graphics](../graphics/README.md) concerns.
