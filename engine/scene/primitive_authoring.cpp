#include "engine/scene/primitive_authoring.h"

#include <algorithm>
#include <array>
#include <cwchar>
#include <format>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::scene {
namespace {
using namespace assets;
constexpr auto              surface_slot = "surface";
std::filesystem::path const material_folder = L"Materials";
std::filesystem::path const primitive_folder = L"Meshes/Primitives";

std::string asset_name(std::string_view const suggested, std::string_view const fallback) {
    std::string name(suggested);
    std::ranges::replace_if(
        name, [](unsigned char const ch) { return ch < 32U || std::string_view("<>:\"/\\|?*").contains(static_cast<char>(ch)); }, '_');
    auto const first = name.find_first_not_of(" .");
    if (first == std::string::npos) {
        return std::string(fallback);
    }
    return name.substr(first, name.find_last_not_of(" .") - first + 1U);
}

std::string available_name(AssetDatabase const& database, std::filesystem::path const& folder, std::string name) {
    auto const exists = [&](std::string const& candidate) {
        auto const wide = std::filesystem::path(std::u8string(candidate.begin(), candidate.end())).native();
        return std::ranges::any_of(database.records(), [&](auto const& record) {
            if (record.folder != folder) {
                return false;
            }
            auto const cleaned = asset_name(record.name, "Asset");
            auto const other = std::filesystem::path(std::u8string(cleaned.begin(), cleaned.end())).native();
            return _wcsicmp(other.c_str(), wide.c_str()) == 0;
        });
    };
    auto const base = name;
    for (unsigned copy = 2U; exists(name); ++copy) {
        name = std::format("{} {}", base, copy);
    }
    return name;
}

bool same_geometry(MeshAsset const& left, MeshAsset const& right) {
    static_assert(std::is_trivially_copyable_v<MeshVertex>);
    static_assert(sizeof(MeshVertex) == sizeof(float) * 18U);
    auto const same_point = [](DirectX::XMFLOAT3 const& a, DirectX::XMFLOAT3 const& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
    return left.texcoord_mask == right.texcoord_mask && left.tangent_texcoord == right.tangent_texcoord &&
           same_point(left.min, right.min) && same_point(left.max, right.max) && left.indices == right.indices &&
           std::ranges::equal(std::as_bytes(std::span(left.vertices)), std::as_bytes(std::span(right.vertices)));
}
} // namespace

assets::AssetId primitive_asset_id(assets::PrimitiveKind kind) {
    constexpr std::array identities{
        AssetId{0xf6f9da64f221557aULL, 0x80142a5a3da2fda2ULL}, AssetId{0x7333147869b8579eULL, 0xb05674519b2b5b7dULL},
        AssetId{0x56736a1f82985ff1ULL, 0x91610c806ec3b265ULL}, AssetId{0x1131f99cd0b95ef4ULL, 0xac99fbe404c9cf6cULL},
        AssetId{0xf48f375140e65b58ULL, 0x88021acf84de5365ULL}, AssetId{0xf762fd2c78e75a9dULL, 0x9d112bcba0f3be04ULL},
        AssetId{0x1ebb65eefc75577cULL, 0x85e2c3bd9cad2375ULL},
    };
    static_assert(identities.size() == primitive_descriptors.size());
    return identities.at(static_cast<std::size_t>(kind));
}

assets::AssetId ensure_default_material_asset(assets::AssetDatabase& database) {
    if (auto const* record = database.find(default_material_asset_id)) {
        if (record->kind() != AssetKind::Material) {
            throw std::invalid_argument("The built-in default material ID belongs to an asset of another kind.");
        }
        return record->id;
    }
    MaterialAsset material;
    material.surface.base_color = {.5F, .5F, .5F};
    material.surface.roughness = .5F;
    return database.create_with_id(default_material_asset_id, available_name(database, material_folder, "Default Surface"),
                                   std::move(material), material_folder);
}

assets::AssetId ensure_primitive_asset(assets::AssetDatabase& database, assets::PrimitiveKind kind) {
    auto const  geometry = primitive_mesh(kind);
    auto const& descriptor = primitive_descriptor(kind);
    auto const  identity = primitive_asset_id(kind);
    auto const  matches = [&](AssetRecord const& record) {
        auto const* mesh = record.get<StaticMeshAsset>();
        if (!mesh || mesh->primitives.size() != 1U || mesh->slots.size() != 1U || mesh->slots.front().identifier() != surface_slot) {
            return false;
        }
        auto const& primitive = mesh->primitives.front();
        return primitive.authored_outward_normals == descriptor.legacy_winding &&
               primitive.cylindrical_bounds == descriptor.cylindrical_bounds &&
               (primitive.mesh == geometry || (primitive.mesh && same_geometry(*primitive.mesh, *geometry)));
    };
    auto const* canonical = database.find(identity);
    if (canonical) {
        if (canonical->kind() != AssetKind::StaticMesh) {
            throw std::invalid_argument("The built-in primitive ID belongs to an asset of another kind.");
        }
        if (matches(*canonical)) {
            return identity;
        }
    }
    // Old or deliberately edited built-ins remain ordinary project assets. Matching geometry can
    // be reused after a rename/move, while changed geometry is never silently restored in place.
    for (auto const& record : database.records()) {
        if (record.kind() == AssetKind::StaticMesh && record.source.empty() && matches(record)) {
            return record.id;
        }
    }
    bool const      occupied = canonical != nullptr;
    auto const      material = ensure_default_material_asset(database);
    StaticMeshAsset mesh{.primitives = {{.mesh = geometry,
                                         .slot = 0U,
                                         .authored_outward_normals = descriptor.legacy_winding,
                                         .cylindrical_bounds = descriptor.cylindrical_bounds}},
                         .slots = {{.name = "Surface", .material = material, .id = surface_slot, .source_key = {}}}};
    auto            name = available_name(database, primitive_folder, std::string(descriptor.label));
    if (occupied) {
        return database.create(std::move(name), std::move(mesh), primitive_folder);
    }
    return database.create_with_id(identity, std::move(name), std::move(mesh), primitive_folder);
}
} // namespace tajs::scene
