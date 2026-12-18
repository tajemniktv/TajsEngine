#pragma once

#include <d3d12.h>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
struct SecondaryHitOptions;

// Direct radiance at a secondary hit. The lookup never substitutes for the
// nearest-hit query, primary identity, environment response or emission.
struct SecondaryEvents {
    unsigned acquired, lookups, reused, stored, collisions, mismatches, misses, queries;
};
struct SecondaryProbeHit {
    unsigned row, source_triangle;
    float    distance;
    unsigned flags;
    bool operator==(SecondaryProbeHit const&) const = default;
};
struct SecondaryMeasurements {
    SecondaryEvents                diffuse{}, glossy{};
    std::vector<SecondaryProbeHit> hits;
    std::uint64_t                  device_bytes = 0, reset_bytes = 0;
    bool                           previous_valid = false;
};

// Only the previous bank can be read. Each fresh computation can populate
// the current bank once. Reused answers expire instead of feeding themselves.
class SecondaryCache {
public:
    bool prepare(graphics::Device& device, SecondaryHitOptions const& options);
    void reset();
    [[nodiscard]] unsigned controls(SecondaryHitOptions const& options, std::uint64_t revision, std::uint64_t preceding) const;
    void begin(graphics::Device& device, ID3D12GraphicsCommandList& list, unsigned controls);
    void bind(ID3D12GraphicsCommandList& list, bool order_writes = false) const;
    void finish(ID3D12GraphicsCommandList& list, std::uint64_t revision, std::uint64_t frame);
    [[nodiscard]] SecondaryMeasurements capture(graphics::Device& device, unsigned probe_updates) const;

private:
    struct Storage;
    std::shared_ptr<Storage> storage_;
    std::uint64_t            revision_ = 0, frame_ = 0;
    unsigned                 bank_ = 0;
    bool                     previous_valid_ = false;
};
} // namespace tajs::renderer
