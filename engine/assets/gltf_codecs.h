#pragma once

#include <cstddef>
#include <memory>

struct cgltf_buffer;
struct cgltf_data;
struct cgltf_primitive;

namespace tajs::assets {
bool gltf_compression_fallback(cgltf_buffer const& buffer);
void decode_gltf_buffer_views(cgltf_data& data, std::size_t payload_limit);

// Owns decompressed accessor storage without changing shared source accessors.
class DecodedGltfPrimitive {
public:
    DecodedGltfPrimitive(cgltf_primitive const& source, std::size_t payload_limit);
    ~DecodedGltfPrimitive();
    DecodedGltfPrimitive(DecodedGltfPrimitive const&) = delete;
    DecodedGltfPrimitive& operator=(DecodedGltfPrimitive const&) = delete;

    [[nodiscard]] cgltf_primitive const& get() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::assets
