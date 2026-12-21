#pragma once

#include <cstdint>
#include <iosfwd>

namespace tajs::assets {
struct CanonicalMesh;

// Uncompressed size for selecting the bulk spooling path.
std::uint64_t canonical_mesh_bulk_size(CanonicalMesh const& mesh);
void write_canonical_mesh_bulk(std::ostream& output, CanonicalMesh const& mesh);
// Checks the wire format. The asset decoder validates the topology and product together.
CanonicalMesh read_canonical_mesh_bulk(std::istream& input, std::uint64_t size);
} // namespace tajs::assets
