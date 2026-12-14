#pragma once
#include "engine/assets/asset_database.h"
#include "engine/assets/catalog.h"

namespace tajs::project {
std::unique_ptr<std::istream> open_object_range(ObjectReader const&, std::string const&, std::uint64_t offset, std::uint64_t size);
}
namespace tajs::assets {
// Byte offsets include the leading section count. The last offset is the object size.
std::vector<std::uint64_t> write_indexed_geometry(std::ostream&, StaticMeshAsset const&, bool compressed);
std::shared_ptr<MeshAsset const> decode_mesh_section(std::istream&, std::uint64_t bytes, unsigned version, bool cutouts);
std::shared_ptr<MeshAsset const> load_mesh_section(project::ObjectReader const&, std::string const& manifest, std::size_t section);
}
