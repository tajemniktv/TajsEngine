// Reuse the engine's existing decoder instead of bundling a second Zstandard.
#include <exr.h>
#include <zstd.h>

exr_result exr_zstd_decompress(const exr_allocator* allocator, const uint8_t* source, size_t source_size, uint8_t* destination,
                               size_t destination_size) {
    (void)allocator;
    size_t const decoded = ZSTD_decompress(destination, destination_size, source, source_size);
    return ZSTD_isError(decoded) || decoded != destination_size ? EXR_ERROR_CORRUPT : EXR_SUCCESS;
}

exr_result exr_zstd_compress(const exr_allocator* allocator, const uint8_t* source, size_t source_size, uint8_t** destination,
                             size_t* destination_size) {
    (void)allocator;
    (void)source;
    (void)source_size;
    *destination = NULL;
    *destination_size = 0;
    return EXR_ERROR_UNSUPPORTED;
}
