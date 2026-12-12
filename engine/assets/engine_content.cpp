#include "engine/assets/engine_content.h"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace tajs::assets {
AssetId engine_primitive_id(PrimitiveKind kind) {
    switch (kind) {
        case PrimitiveKind::Box:
            return {engine_content_namespace, 0x8001000000000101ULL};
        case PrimitiveKind::Column:
            return {engine_content_namespace, 0x8001000000000102ULL};
        case PrimitiveKind::Plane:
            return {engine_content_namespace, 0x8001000000000103ULL};
        case PrimitiveKind::Sphere:
            return {engine_content_namespace, 0x8001000000000104ULL};
        case PrimitiveKind::Cylinder:
            return {engine_content_namespace, 0x8001000000000105ULL};
        case PrimitiveKind::Cone:
            return {engine_content_namespace, 0x8001000000000106ULL};
        case PrimitiveKind::Capsule:
            return {engine_content_namespace, 0x8001000000000107ULL};
    }
    throw std::invalid_argument("Unknown engine primitive.");
}

std::span<AssetRecord const> engine_content() {
    static auto const catalog = [] {
        std::vector<AssetRecord> records;
        auto const               add = [&](AssetId id, std::string name, std::string folder, AssetPayload payload) {
            records.push_back({.id = id,
                               .name = std::move(name),
                               .folder = std::move(folder),
                               .source = {},
                               .source_key = {},
                               .payload = std::make_shared<AssetPayload const>(std::move(payload)),
                               .import_provenance = {}});
        };
        MaterialAsset material;
        material.surface.base_color = {.5F, .5F, .5F};
        material.surface.roughness = .5F;
        add(engine_material_id, "Default Surface", "Materials", std::move(material));
        // One opaque white texel, stored as PNG so explicit duplicates use the native image codec.
        auto image = std::make_shared<ImageAsset>();
        image->encoded = {137, 80, 78, 71,  13, 10,  26, 10,  0,   0,   0, 13, 73, 72, 68, 82, 0,  0,   0,   1,  0,   0,   0,   1,
                          8,   6,  0,  0,   0,  31,  21, 196, 137, 0,   0, 0,  13, 73, 68, 65, 84, 120, 156, 99, 248, 255, 255, 255,
                          127, 0,  9,  251, 3,  253, 42, 134, 227, 138, 0, 0,  0,  0,  73, 69, 78, 68,  174, 66, 96,  130};
        add(engine_white_id, "White", "Textures", Texture2DAsset{.image = std::move(image), .extent = {1, 1}});
        for (auto const& descriptor : primitive_descriptors) {
            StaticMeshAsset mesh{.primitives = {{.mesh = primitive_mesh(descriptor.kind),
                                                 .slot = 0U,
                                                 .authored_outward_normals = descriptor.legacy_winding,
                                                 .cylindrical_bounds = descriptor.cylindrical_bounds}},
                                 .slots = {{.name = "Surface", .material = engine_material_id, .id = "surface", .source_key = {}}}};
            add(engine_primitive_id(descriptor.kind), std::string(descriptor.label), "Meshes/Primitives", std::move(mesh));
        }
        return records;
    }();
    return catalog;
}

AssetRecord const* engine_asset(AssetId id) {
    if (!reserved_engine_id(id)) {
        return nullptr;
    }
    auto const records = engine_content();
    auto const found = std::ranges::find(records, id, &AssetRecord::id);
    return found == records.end() ? nullptr : &*found;
}
} // namespace tajs::assets
