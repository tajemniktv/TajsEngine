# TinyEXR image decoder

The unmodified C11 sources are pinned to upstream tag `v3.4.0`, commit
`9b565f64599fe25accf6ba41245c07587c4fa7f4`. Every copied upstream file is
hashed in `thirdparty/asset-codecs.lock.json`; the BSD license ships with the
application. The legacy C++ header implementation is not compiled.

The engine uses the in-tree DEFLATE codecs, without libdeflate, CUDA, Vulkan,
or a second Zstandard distribution. `engine/platform/exr_zstd.c` bridges reads
to the existing Basis Universal Zstandard decoder. Zstandard writing is disabled.
The upstream memory writer is available for independent decoder regression
fixtures; production imports do not rewrite EXR sources.

The engine adapter accepts flat RGB(A), Y(A), and luminance/chroma images,
including tiled/mipmapped storage, half/float/integer channels, data/display
windows, and chromaticities. It rejects deep data and ambiguous image layers
instead of selecting an arbitrary image. DWAA/DWAB are not implemented by this
decoder and produce an explicit unsupported-compression diagnostic.
