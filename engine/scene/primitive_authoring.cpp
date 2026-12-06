#include "engine/scene/primitive_authoring.h"

#include <algorithm>
#include <cwchar>
#include <format>
#include <span>
#include <stdexcept>
#include <type_traits>

namespace tajs::scene
    {
    namespace
        {
        using namespace assets;
        constexpr auto              surface_slot     = "surface";
        const std::filesystem::path material_folder  = L"Materials";
        const std::filesystem::path primitive_folder = L"Meshes/Primitives";

        std::string asset_name(std::string_view suggested, std::string_view fallback)
            {
            std::string name(suggested);
            std::ranges::replace_if(
                                    name,
                                    [](unsigned char ch)
                                        {
                                       return ch < 32U || std::string_view("<>:\"/\\|?*") . contains(static_cast <char>(ch));
                                        },
                                    '_'
                                   );
            const auto first = name . find_first_not_of(" .");
            if (first == name . npos)
                return std::string(fallback);
            return name . substr(first, name . find_last_not_of(" .") - first + 1U);
            }

        std::string available_name(const AssetDatabase & database, const std::filesystem::path & folder, std::string name)
            {
            const auto exists = [&](const std::string & candidate)
                {
                const auto wide = std::filesystem::path(std::u8string(candidate . begin(), candidate . end())) . native();
                return std::ranges::any_of(
                                           database . records(),
                                           [&](const auto & record)
                                               {
                                               if (record . folder != folder)
                                                   return false;
                                               const auto cleaned = asset_name(record . name, "Asset");
                                               const auto other = std::filesystem::path(std::u8string(cleaned . begin(), cleaned . end())) .
                                                       native();
                                               return _wcsicmp(other . c_str(), wide . c_str()) == 0;
                                               }
                                          );
                };
            const auto base = name;
            for (unsigned copy = 2U; exists(name); ++copy)
                name = std::format("{} {}", base, copy);
            return name;
            }

        bool same_geometry(const MeshAsset & left, const MeshAsset & right)
            {
            static_assert(std::is_trivially_copyable_v <MeshVertex>);
            static_assert(sizeof(MeshVertex) == sizeof(float) * 14U);
            const auto same_point = [](const DirectX::XMFLOAT3 & a, const DirectX::XMFLOAT3 & b)
                {
                return a . x == b . x && a . y == b . y && a . z == b . z;
                };
            return left . texcoord_mask == right . texcoord_mask && left . tangent_texcoord == right . tangent_texcoord &&
                   same_point(left . min, right . min) && same_point(left . max, right . max) && left . indices == right . indices &&
                   std::ranges::equal(std::as_bytes(std::span(left . vertices)), std::as_bytes(std::span(right . vertices)));
            }
        } // namespace

    assets::AssetId ensure_primitive_asset(assets::AssetDatabase & database, assets::PrimitiveKind kind)
        {
        const auto             geometry = primitive_mesh(kind);
        const bool             column   = kind == PrimitiveKind::Column;
        const std::string_view name     = column ? "Column" : "Box";
        for (const auto & record : database . records())
            {
            if (record . kind() != AssetKind::StaticMesh || record . folder != primitive_folder ||
                (record . name != name && !record . name . starts_with(std::string(name) + ' ')))
                continue;
            const auto * mesh = record . get <StaticMeshAsset>();
            if (mesh -> primitives . size() != 1U || mesh -> slots . size() != 1U || mesh -> slots . front() . identifier() != surface_slot)
                continue;
            const auto & primitive = mesh -> primitives . front();
            if (primitive . authored_outward_normals && primitive . cylindrical_bounds == column &&
                (primitive . mesh == geometry || (primitive . mesh && same_geometry(*primitive . mesh, *geometry))))
                {
                return record . id;
                }
            }
        AssetId material;
        for (const auto & record : database . records())
            {
            if (record . kind() == AssetKind::Material && record . folder == material_folder && record . name == "Default Surface")
                {
                material = record . id;
                break;
                }
            }
        if (!material)
            material = database . create(available_name(database, material_folder, "Default Surface"), MaterialAsset{}, material_folder);
        return database . create(
                                 available_name(database, primitive_folder, std::string(name)),
                                 StaticMeshAsset{{{geometry, 0U, true, column}}, {{"Surface", material, surface_slot, {}}}},
                                 primitive_folder
                                );
        }
    } // namespace tajs::scene
