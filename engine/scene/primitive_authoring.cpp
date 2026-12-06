#include "engine/scene/primitive_authoring.h"

#include <algorithm>
#include <cwchar>
#include <format>
#include <span>
#include <type_traits>

namespace tajs::scene
    {
    namespace
        {
        using namespace assets;
        constexpr auto              surface_slot     = "surface";
        std::filesystem::path const material_folder  = L"Materials";
        std::filesystem::path const primitive_folder = L"Meshes/Primitives";

        std::string asset_name(std::string_view const suggested, std::string_view const fallback)
            {
            std::string name(suggested);
            std::ranges::replace_if(
                                    name,
                                    [](unsigned char const ch)
                                        {
                                       return ch < 32U || std::string_view("<>:\"/\\|?*") . contains(static_cast <char>(ch));
                                        },
                                    '_'
                                   );
            auto const first = name . find_first_not_of(" .");
            if (first == std::string::npos)
                {
                return std::string(fallback);
                }
            return name . substr(first, name . find_last_not_of(" .") - first + 1U);
            }

        std::string available_name(AssetDatabase const & database, std::filesystem::path const & folder, std::string name)
            {
            auto const exists = [&](std::string const & candidate)
                {
                auto const wide = std::filesystem::path(std::u8string(candidate . begin(), candidate . end())) . native();
                return std::ranges::any_of(
                                           database . records(),
                                           [&](auto const & record)
                                               {
                                               if (record . folder != folder)
                                                   {
                                                   return false;
                                                   }
                                               auto const cleaned = asset_name(record . name, "Asset");
                                               auto const other = std::filesystem::path(std::u8string(cleaned . begin(), cleaned . end())) .
                                                       native();
                                               return _wcsicmp(other . c_str(), wide . c_str()) == 0;
                                               }
                                          );
                };
            auto const base = name;
            for (unsigned copy = 2U; exists(name); ++copy)
                {
                name = std::format("{} {}", base, copy);
                }
            return name;
            }

        bool same_geometry(MeshAsset const & left, MeshAsset const & right)
            {
            static_assert(std::is_trivially_copyable_v <MeshVertex>);
            static_assert(sizeof(MeshVertex) == sizeof(float) * 14U);
            auto const same_point = [](DirectX::XMFLOAT3 const & a, DirectX::XMFLOAT3 const & b)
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
        auto const             geometry = primitive_mesh(kind);
        bool const             column   = kind == PrimitiveKind::Column;
        std::string_view const name     = column ? "Column" : "Box";
        for (auto const & record : database . records())
            {
            if (record . kind() != AssetKind::StaticMesh || record . folder != primitive_folder ||
                (record . name != name && !record . name . starts_with(std::string(name) + ' ')))
                {
                continue;
                }
            auto const * mesh = record . get <StaticMeshAsset>();
            if (mesh -> primitives . size() != 1U || mesh -> slots . size() != 1U || mesh -> slots . front() . identifier() != surface_slot)
                {
                continue;
                }
            if (auto const & primitive = mesh -> primitives . front();
                primitive . authored_outward_normals && primitive . cylindrical_bounds == column &&
                (primitive . mesh == geometry || (primitive . mesh && same_geometry(*primitive . mesh, *geometry))))
                {
                return record . id;
                }
            }
        AssetId material;
        for (auto const & record : database . records())
            {
            if (record . kind() == AssetKind::Material && record . folder == material_folder && record . name == "Default Surface")
                {
                material = record . id;
                break;
                }
            }
        if (!material)
            {
            material = database . create(available_name(database, material_folder, "Default Surface"), MaterialAsset{}, material_folder);
            }
        return database . create(
                                 available_name(database, primitive_folder, std::string(name)),
                                 StaticMeshAsset{.primitives = {{.mesh = geometry, .slot = 0U, .authored_outward_normals = true, .cylindrical_bounds = column}}, .slots = {{
                                         .name = "Surface",
                                         .material = material,
                                         .id = surface_slot,
                                         .source_key = {}
                                         }}},
                                 primitive_folder
                                );
        }
    } // namespace tajs::scene
