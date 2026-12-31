#include "engine/assets/mesh_stream.h"
#include "engine/assets/model_source.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/engine_content.h"
#include "engine/assets/collision.h"
#include "engine/platform/tga_image.h"

#include "engine/assets/material_edit.h"
#include "engine/assets/import_material.h"
#include "engine/assets/material_graph.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/hdr_image.h"

#include <meshoptimizer.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <concepts>
#include <istream>
#include <iterator>
#include <ostream>
#include <format>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace tajs::assets {
namespace {
constexpr auto first_texture = static_cast<std::size_t>(MaterialProperty::BaseColorTexture);

std::filesystem::path normalized_folder(std::filesystem::path folder) {
    folder = folder.lexically_normal();
    if (folder == ".") {
        return {};
    }
    if (!folder.empty() && !folder.has_filename()) {
        folder = folder.parent_path();
    }
    if (folder.has_root_path() || std::ranges::find(folder, std::filesystem::path("..")) != folder.end()) {
        throw std::invalid_argument("Asset folders must stay inside the project library.");
    }
    return folder;
}

std::filesystem::path normalized_source(std::filesystem::path const& source) {
    return source.empty() ? source : std::filesystem::weakly_canonical(std::filesystem::absolute(source));
}

bool matches_source(std::filesystem::path const& left, std::filesystem::path const& right) {
    if (left == right) {
        return true;
    }
    if (left.empty() || right.empty()) {
        return false;
    }
    std::error_code error;
    return std::filesystem::equivalent(left, right, error);
}

MaterialProperty find_property(std::string_view key) {
    if (constexpr std::string_view prefix = "material."; key.starts_with(prefix)) {
        key.remove_prefix(prefix.size());
    }
    auto const metadata = std::ranges::find(material_properties, key, &MaterialPropertyMetadata::name);
    if (metadata == material_properties.end()) {
        throw std::invalid_argument("Unknown material property.");
    }
    return static_cast<MaterialProperty>(metadata - material_properties.begin());
}

bool is_material(AssetKind const kind) { return kind == AssetKind::Material || kind == AssetKind::MaterialInstance; }

void check_text(std::string_view const text, char const* message) {
    if (text.find_first_not_of(" \t") == std::string_view::npos || text.find_first_of("\r\n") != std::string_view::npos ||
        text.find('\0') != std::string_view::npos) {
        throw std::invalid_argument(message);
    }
}

template <class V> bool finite_vector(V const& value) {
    if (!std::isfinite(value.x) || !std::isfinite(value.y)) {
        return false;
    }
    if constexpr (requires { value.z; }) {
        if (!std::isfinite(value.z)) {
            return false;
        }
    }
    if constexpr (requires { value.w; }) {
        if (!std::isfinite(value.w)) {
            return false;
        }
    }
    return true;
}

} // namespace

void validate_mesh_streams(MeshAsset const& mesh, bool allow_terrain_cutouts) {
    validate_mesh_deformation(mesh);
    auto const primitive_size = vertices_per_primitive(mesh.topology);
    if (primitive_size == 0 || mesh.shading > MeshShading::SurfaceWithoutNormalMaps || mesh.vertices.empty() ||
        (mesh.indices.empty() && (!allow_terrain_cutouts || mesh.topology != MeshTopology::Triangles)) ||
        mesh.indices.size() % primitive_size != 0U || mesh.texcoord_mask > 3 || mesh.tangent_texcoord > 1U || !finite_vector(mesh.min) ||
        !finite_vector(mesh.max) || mesh.min.x > mesh.max.x || mesh.min.y > mesh.max.y || mesh.min.z > mesh.max.z ||
        std::ranges::any_of(mesh.vertices, [](MeshVertex const& vertex) {
            return !finite_vector(vertex.position) || !finite_vector(vertex.normal) || !finite_vector(vertex.uv) ||
                   !finite_vector(vertex.tangent) || !finite_vector(vertex.uv1) || !finite_vector(vertex.color) || vertex.color.x < 0.0F ||
                   vertex.color.y < 0.0F || vertex.color.z < 0.0F || vertex.color.w < 0.0F || vertex.color.w > 1.0F;
        })) {
        throw std::invalid_argument("The mesh primitive contains invalid geometry, bounds, or UV channels.");
    }
    for (auto index : mesh.indices) {
        if (index >= mesh.vertices.size()) {
            throw std::invalid_argument("The mesh primitive contains an out-of-range index.");
        }
        auto const& p = mesh.vertices[index].position;
        if (p.x < mesh.min.x || p.x > mesh.max.x || p.y < mesh.min.y || p.y > mesh.max.y || p.z < mesh.min.z || p.z > mesh.max.z) {
            throw std::invalid_argument("The mesh bounds exclude an indexed vertex.");
        }
    }
}

namespace {
using MaterialMask = std::bitset<material_property_count>;
constexpr MaterialMask all_parameters = ~MaterialMask{};

void check_material(MaterialAsset const& material, MaterialMask const& active) {
    if (material.surface.metallic_texture.image)
        throw std::invalid_argument("A native material cannot embed a metallic image.");
    auto const invalid_mapping = [](TextureMapping const& binding) {
        return (binding.texcoord > 1U || binding.address_u > TextureAddress::Mirror || binding.address_v > TextureAddress::Mirror ||
                !std::ranges::all_of(binding.transform.offset, [](float value) { return std::isfinite(value); }) ||
                !std::ranges::all_of(binding.transform.scale, [](float value) { return std::isfinite(value); }) ||
                !std::isfinite(binding.transform.rotation) || !valid_texture_sampling(binding.sampling));
    };
    SurfaceMaterial validated;
    for (std::size_t i = 0U; i < material_property_count; ++i) {
        auto const property = static_cast<MaterialProperty>(i);
        if (is_material_texture(property)) {
            if (material_texture(material.surface, property).image) {
                throw std::invalid_argument("Native materials must reference texture assets instead of embedding images.");
            }
            auto const& binding = material.textures[i - first_texture];
            if (active.test(i) &&
                (invalid_mapping(texture_mapping(binding)) || (binding.metallic_roughness && binding.metallic_roughness->metallic_mapping &&
                                                               invalid_mapping(*binding.metallic_roughness->metallic_mapping)))) {
                throw std::invalid_argument("The material has an invalid texture binding.");
            }
            if (active.test(i) && binding.metallic_roughness) {
                if (property != MaterialProperty::MetallicRoughnessTexture || !binding.metallic_roughness->valid(binding.texture)) {
                    throw std::invalid_argument("Invalid metallic and roughness texture expression.");
                }
            }
        } else if (active.test(i)) {
            auto const value = material_property_value(material.surface, property);
            static_cast<void>(material_detail::set_value(validated, property, value));
        }
    }
    validate_material_parameters(validated);
}

bool changes_hair_optics(AssetRecord const& prior, AssetRecord const& proposed) {
    auto const different_parameters = [](SurfaceMaterial const& a, SurfaceMaterial const& b) {
        return a.hair != b.hair || a.index_of_refraction != b.index_of_refraction;
    };
    if (auto const* material = proposed.get<MaterialAsset>()) {
        return different_parameters(prior.get<MaterialAsset>()->surface, material->surface);
    }
    if (auto const* instance = proposed.get<MaterialInstanceAsset>()) {
        auto const& previous = *prior.get<MaterialInstanceAsset>();
        auto const  changed_mask = instance->overridden ^ previous.overridden;
        return instance->parent != previous.parent || changed_mask.test(static_cast<std::size_t>(MaterialProperty::Hair)) ||
               changed_mask.test(static_cast<std::size_t>(MaterialProperty::IndexOfRefraction)) ||
               different_parameters(previous.overrides.surface, instance->overrides.surface);
    }
    return false;
}

void check_payload(AssetPayload const& payload) {
    std::visit(
        []<class T>(T const& asset) {
            if constexpr (std::is_same_v<T, StaticMeshAsset>) {
                if (asset.canonical) {
                    validate_canonical_product(asset);
                }
                auto const validate_paint = [&](PaintedMeshSurface const* paint) {
                    if ((paint->slope_enabled && !asset.terrain) || !paint->material || paint->columns < 2U || paint->rows < 2U ||
                        paint->columns > 1025U || paint->rows > 1025U ||
                        (!paint->weights.empty() && paint->weights.size() != static_cast<std::size_t>(paint->columns) * paint->rows) ||
                        (!paint->override_weights.empty() &&
                         paint->override_weights.size() != static_cast<std::size_t>(paint->columns) * paint->rows) ||
                        !(paint->slope_low_degrees >= 0.F && paint->slope_high_degrees <= 90.F &&
                          paint->slope_low_degrees < paint->slope_high_degrees) ||
                        (!paint->slope_enabled && (paint->weights.empty() != !paint->mask)) ||
                        std::ranges::any_of(asset.primitives, [](auto const& primitive) {
                            return !primitive.mesh || (primitive.mesh->texcoord_mask & 2U) == 0U;
                        })) {
                        throw std::invalid_argument("A painted mesh needs a material, valid weights and UV1.");
                    }
                };
                if (asset.paint)
                    validate_paint(&*asset.paint);
                for (auto const& paint : asset.paint_layers)
                    validate_paint(&paint);
                if (asset.paint_layers.size() > 1U) {
                    throw std::invalid_argument("A painted mesh supports at most two overlay layers.");
                }
                if (!asset.paint && !asset.paint_layers.empty()) {
                    throw std::invalid_argument("Additional paint layers require a first layer.");
                }
                if (auto const& modifiers = asset.paint_modifiers) {
                    if (modifiers->columns < 2U || modifiers->rows < 2U || modifiers->columns > 1025U || modifiers->rows > 1025U ||
                        (!modifiers->rgba.empty() &&
                         modifiers->rgba.size() != static_cast<std::size_t>(modifiers->columns) * modifiers->rows * 4U) ||
                        (modifiers->rgba.empty() != !modifiers->image) || std::ranges::any_of(asset.primitives, [](auto const& primitive) {
                            return !primitive.mesh || (primitive.mesh->texcoord_mask & 2U) == 0U;
                        }))
                        throw std::invalid_argument("A painted modifier map needs a valid grid and UV1.");
                }
                if (asset.terrain) {
                    validate_terrain(*asset.terrain);
                    auto const& source = *asset.terrain;
                    auto const  columns = (source.columns - 2U) / source.chunk_cells + 1U;
                    auto const  rows = (source.rows - 2U) / source.chunk_cells + 1U;
                    if (asset.primitives.size() != static_cast<std::size_t>(columns) * rows || asset.slots.size() != 1U) {
                        throw std::invalid_argument("A terrain recipe needs its complete chunk grid and one material slot.");
                    }
                    for (std::size_t index = 0U; index < asset.primitives.size(); ++index) {
                        auto const& primitive = asset.primitives[index];
                        auto const& chunk = primitive.terrain_lods;
                        if (!chunk || chunk->levels.empty() || primitive.slot != 0U || chunk->levels.front().mesh != primitive.mesh ||
                            chunk->levels.front().maximum_error_m != 0 || chunk->first_column != (index % columns) * source.chunk_cells ||
                            chunk->first_row != (index / columns) * source.chunk_cells ||
                            chunk->cell_columns != std::min(source.chunk_cells, source.columns - 1U - chunk->first_column) ||
                            chunk->cell_rows != std::min(source.chunk_cells, source.rows - 1U - chunk->first_row)) {
                            throw std::invalid_argument(
                                "Terrain geometry must retain its full-resolution source and stable chunk identity.");
                        }
                        auto const total_cells = static_cast<std::size_t>(chunk->cell_columns) * chunk->cell_rows;
                        auto       active_cells = total_cells;
                        if (!source.cutout_cells.empty()) {
                            for (unsigned row = chunk->first_row; row < chunk->first_row + chunk->cell_rows; ++row) {
                                for (unsigned col = chunk->first_column; col < chunk->first_column + chunk->cell_columns; ++col) {
                                    active_cells -= terrain_cell_cutout(source, col, row);
                                }
                            }
                        }
                        if (!primitive.mesh || primitive.mesh->indices.size() != active_cells * 6U ||
                            (active_cells != total_cells && chunk->levels.size() != 1U)) {
                            throw std::invalid_argument("Terrain chunks must use the matching fine cell topology.");
                        }
                        float previous_error = 0;
                        for (auto const& level : chunk->levels) {
                            if (!level.mesh || level.mesh->topology != MeshTopology::Triangles ||
                                (level.mesh->indices.empty() != (active_cells == 0U)) || !std::isfinite(level.maximum_error_m) ||
                                level.maximum_error_m < previous_error) {
                                throw std::invalid_argument("Terrain LODs need triangle geometry and finite conservative error bounds.");
                            }
                            previous_error = level.maximum_error_m;
                        }
                    }
                }
                if (asset.primitives.empty() || asset.slots.empty() ||
                    static_cast<unsigned>(asset.collision) >= shared_collision_names.size() || !std::isfinite(asset.collision_padding_m) ||
                    asset.collision_padding_m < 0.0F || asset.collision_padding_m > 10'000.0F) {
                    throw std::invalid_argument("A static mesh must have primitives and material slots.");
                }
                std::unordered_set<std::string_view> names;
                std::unordered_set<std::string_view> identities;
                for (auto const& slot : asset.slots) {
                    check_text(slot.name, "A material slot requires a name.");
                    check_text(slot.identifier(), "A material slot requires a valid identity.");
                    if (!names.insert(slot.name).second) {
                        throw std::invalid_argument("Material slot names must be distinct.");
                    }
                    if (!identities.insert(slot.identifier()).second) {
                        throw std::invalid_argument("Material slot identities must be distinct.");
                    }
                }
                for (auto const& primitive : asset.primitives) {
                    if (!primitive.mesh || primitive.slot >= asset.slots.size()) {
                        throw std::invalid_argument("A static mesh primitive references an invalid material slot.");
                    }
                    validate_mesh_streams(*primitive.mesh, asset.terrain && !asset.terrain->cutout_cells.empty());
                }
                std::unordered_set<std::string_view> variants;
                for (auto const& variant : asset.variants) {
                    check_text(variant.name, "A material variant needs a name.");
                    check_text(variant.key, "A material variant needs a source identity.");
                    if (!variants.insert(variant.key).second) {
                        throw std::invalid_argument("Material variant identities must be distinct.");
                    }
                    std::unordered_set<std::string_view> mapped;
                    for (auto const& binding : variant.materials) {
                        if (!binding.material || !identities.contains(binding.slot) || !mapped.insert(binding.slot).second) {
                            throw std::invalid_argument("A material variant needs distinct, valid slot-to-material mappings.");
                        }
                    }
                }
            } else if constexpr (std::is_same_v<T, MaterialAsset>) {
                if (asset.shading_model != ShadingModel::PhysicallyBased) {
                    throw std::invalid_argument("Unknown shading model.");
                }
                check_material(asset, all_parameters);
            } else if constexpr (std::is_same_v<T, MaterialInstanceAsset>) {
                if (!asset.parent) {
                    throw std::invalid_argument("A material instance needs a parent material.");
                }
                check_material(asset.overrides, asset.overridden);
            } else if constexpr (std::is_same_v<T, Texture2DAsset>) {
                if (!asset.image || asset.image->bytes().empty() || asset.color_space > TextureColorSpace::Linear ||
                    asset.group > TextureGroup::Preserve || asset.max_dimension > 16384U ||
                    (asset.max_dimension &&
                     (asset.max_dimension < 256 || asset.max_dimension > 8192 || !std::has_single_bit(asset.max_dimension))) ||
                    asset.compression > TextureCompression::BC5MetallicRoughness ||
                    (asset.extent.width == 0U) != (asset.extent.height == 0U) || asset.extent.width > 16'384U ||
                    asset.extent.height > 16'384U) {
                    throw std::invalid_argument("A texture needs an image and valid import options.");
                }
                if (asset.normal_selection && (asset.compression_override || !normal_selection_exclusion(asset).empty() ||
                                               asset.normal_selection->choose() != asset.compression)) {
                    throw std::invalid_argument("Measured normal selection does not match the texture product.");
                }
                if (asset.max_dimension && asset.compression != TextureCompression::None) {
                    auto [w, h] = platform::texture_image_dimensions(asset.image->bytes());
                    while (std::max(w, h) > asset.max_dimension) {
                        w = std::max(1U, w / 2);
                        h = std::max(1U, h / 2);
                    }
                    if (w % 4 || h % 4)
                        throw std::invalid_argument("Choose an uncompressed texture or a block-aligned size limit.");
                }
                if (requires_linear_slot(asset.compression) && asset.color_space == TextureColorSpace::SRgb) {
                    throw std::invalid_argument("BC5 requires linear or automatic color space.");
                }
            } else if constexpr (std::is_same_v<T, EnvironmentTextureAsset>) {
                if (asset.sky) {
                    if (asset.image_based || !asset.encoded.empty()) {
                        throw std::invalid_argument("A procedural sky cannot also contain image data.");
                    }
                    validate_procedural_sky(*asset.sky);
                } else {
                    if (asset.encoded.empty()) {
                        throw std::invalid_argument("An environment texture needs HDR image data.");
                    }
                    if (asset.image_based)
                        validate_image_based_environment(*asset.image_based);
                }
            } else if constexpr (std::is_same_v<T, SceneAsset>) {
                if (asset.graph.scene_projection) {
                    throw std::invalid_argument("Store Scene edits as source links and overrides before publishing an asset.");
                }
                static_cast<void>(scene::validate_graph(asset.graph));
            } else if constexpr (std::is_same_v<T, AnimationSetAsset>) {
                validate_animation_set(asset);
            }
        },
        payload);
}

bool valid_texture_slot(TextureCompression compression, std::size_t const index) {
    auto const property = static_cast<MaterialProperty>(first_texture + index);
    if (compression == TextureCompression::BC4)
        return property == MaterialProperty::OcclusionTexture;
    if (compression == TextureCompression::BC5MetallicRoughness)
        return property == MaterialProperty::MetallicRoughnessTexture;
    return compression != TextureCompression::BC5 || property == MaterialProperty::NormalTexture ||
           property == MaterialProperty::CoatNormalTexture;
}

bool separate_inputs(auto const& primary, auto const& metallic, bool independent) {
    if (independent || primary.generate_mips != metallic.generate_mips || primary.max_dimension != metallic.max_dimension)
        return true;
    if (primary.image == metallic.image)
        return false;
    auto const [w, h] = platform::texture_image_dimensions(primary.image->bytes());
    auto const [mw, mh] = platform::texture_image_dimensions(metallic.image->bytes());
    return w != mw || h != mh;
}

void validate_roughness_sources(Texture2DAsset const& primary, Texture2DAsset const* metallic,
                                MetallicRoughnessExpression const& expression) {
    auto const validate = [&](Texture2DAsset const& texture, bool product) {
        if (!texture.image || platform::is_hdr_image(texture.image->bytes()))
            throw std::invalid_argument("Metallic and roughness packing requires linear UNORM inputs.");
        auto [w, h] = platform::texture_image_dimensions(texture.image->bytes());
        if (!product || expression.product_format(texture.compression) == TextureCompression::None)
            return;
        while (texture.max_dimension && std::max(w, h) > texture.max_dimension) {
            w = std::max(1U, w / 2);
            h = std::max(1U, h / 2);
        }
        if (w % 4 || h % 4)
            throw std::invalid_argument("A compressed metallic and roughness product requires block-aligned dimensions.");
    };
    validate(primary, true);
    if (metallic)
        validate(*metallic, metallic->image && separate_inputs(primary, *metallic,
                                                               expression.metallic_mapping.has_value() ||
                                                                   expression.product_format(primary.compression) !=
                                                                       expression.product_format(metallic->compression)));
}

Texture2DAsset const& texture_source(AssetDatabase const& database, AssetId id) {
    auto const* record = database.find(id);
    auto const* texture = record ? record->get<Texture2DAsset>() : nullptr;
    if (!texture)
        throw std::invalid_argument("A material texture source must reference a 2D texture.");
    return *texture;
}

void check_dependency_ids(AssetDatabase const& db, AssetRecord const& record) {
    for (auto const id : record.dependencies()) {
        if (db.find(id) == nullptr) {
            throw std::invalid_argument(std::format("Missing asset dependency {}.", asset_id_string(id)));
        }
    }
}

void check_dependencies(AssetDatabase const& db, AssetRecord const& record) {
    auto const require_input = [&](AssetId const id) -> AssetKind {
        auto const* target = db.find(id);
        if (target == nullptr) {
            throw std::invalid_argument(std::format("Missing asset dependency {}.", asset_id_string(id)));
        }
        return target->kind();
    };
    check_dependency_ids(db, record);
    if (auto const* animation = record.get<AnimationSetAsset>()) {
        for (auto const material : animation->materials) {
            if (material && !is_material(require_input(material))) {
                throw std::invalid_argument("Animation material targets must reference material assets.");
            }
        }
    }
    if (auto const* mesh = record.get<StaticMeshAsset>()) {
        if (mesh->paint && !is_material(require_input(mesh->paint->material))) {
            throw std::invalid_argument("A painted mesh layer must reference a material or material instance.");
        }
        for (auto const& layer : mesh->paint_layers) {
            if (!is_material(require_input(layer.material))) {
                throw std::invalid_argument("A painted mesh layer must reference a material or material instance.");
            }
        }
        for (auto const& slot : mesh->slots) {
            if (slot.material && !is_material(require_input(slot.material))) {
                throw std::invalid_argument("A mesh slot must reference a material or material instance.");
            }
        }
        for (auto const& variant : mesh->variants) {
            for (auto const& binding : variant.materials) {
                if (!is_material(require_input(binding.material))) {
                    throw std::invalid_argument("A mesh variant must reference a material or material instance.");
                }
            }
        }
    }
    if (auto const* source = record.get<SceneAsset>()) {
        for (auto const& entity : source->graph.records()) {
            if (entity.components.animation_player &&
                require_input(entity.components.animation_player->source) != AssetKind::AnimationSet) {
                throw std::invalid_argument("A Scene animation player needs an Animation Set asset.");
            }
            if (entity.composition && require_input(entity.composition->source) != AssetKind::Scene) {
                throw std::invalid_argument("A linked instance needs a Scene source asset.");
            }
            if (auto const& mesh = entity.components.static_mesh; mesh.has_value()) {
                if (!has_mesh_geometry(require_input(mesh->mesh))) {
                    throw std::invalid_argument("A Scene mesh component needs a Static Mesh asset.");
                }
                if (!mesh->materials.empty()) {
                    auto const& slots = db.find(mesh->mesh)->get<StaticMeshAsset>()->slots;
                    for (auto const& material : mesh->materials) {
                        if (!is_material(require_input(material.material)) ||
                            !std::ranges::contains(slots, material.slot, &MaterialSlot::identifier)) {
                            throw std::invalid_argument("A Scene needs valid named material slots.");
                        }
                    }
                }
            }
            if (auto const& terrain = entity.components.terrain) {
                if (terrain->surface.mesh && require_input(terrain->surface.mesh) != AssetKind::Terrain) {
                    throw std::invalid_argument("A shared terrain placement needs a Terrain asset.");
                }
                if (terrain->local) {
                    for (auto reference : terrain_data_references(*terrain->local)) {
                        if (!is_material(require_input(reference))) {
                            throw std::invalid_argument("Terrain surface references must be materials.");
                        }
                    }
                }
            }
            if (auto const& collider = entity.components.collider;
                collider && collider->mesh && !has_mesh_geometry(require_input(collider->mesh))) {
                throw std::invalid_argument("A Scene mesh collider needs a Static Mesh asset.");
            }
            if (auto const& environment = entity.components.environment;
                environment && environment->texture && require_input(environment->texture) != AssetKind::EnvironmentTexture) {
                throw std::invalid_argument("A Scene environment needs an Environment Texture asset.");
            }
        }
    }
    auto const check_textures = [&](MaterialAsset const& material, MaterialMask const& active) {
        for (std::size_t i = 0U; i < material.textures.size(); ++i) {
            auto const target = material.textures[i].texture;
            if (!active.test(first_texture + i) || !target) {
                continue;
            }
            auto const* texture = db.find(target);
            if (texture->kind() != AssetKind::Texture2D) {
                throw std::invalid_argument("A material binding must reference a 2D texture.");
            }
            if (!material.textures[i].metallic_roughness && !valid_texture_slot(texture->texture_compression(), i)) {
                throw std::invalid_argument("BC4/BC5 texture channel layout is incompatible with this material binding.");
            }
            if (auto const& expression = material.textures[i].metallic_roughness) {
                auto const* metallic = expression->metallic_texture ? &texture_source(db, expression->metallic_texture) : nullptr;
                validate_roughness_sources(*texture->get<Texture2DAsset>(), metallic, *expression);
            }
        }
    };
    if (auto const* material = record.get<MaterialAsset>()) {
        check_textures(*material, all_parameters);
    }
    if (auto const* instance = record.get<MaterialInstanceAsset>()) {
        if (!is_material(require_input(instance->parent))) {
            throw std::invalid_argument("A material instance parent must be a material or material instance.");
        }
        check_textures(instance->overrides, instance->overridden);
        auto effective = db.resolve_authored_material(instance->parent).surface;
        for (std::size_t i = 0; i < material_property_count; ++i) {
            auto const property = static_cast<MaterialProperty>(i);
            if (instance->overridden.test(i) && !is_material_texture(property)) {
                static_cast<void>(
                    material_detail::set_value(effective, property, material_property_value(instance->overrides.surface, property)));
            }
        }
        validate_material_parameters(effective);
    }
    if (auto const* texture = record.get<Texture2DAsset>()) {
        auto const check_usage = [&](MaterialAsset const& material, MaterialMask const& active) {
            for (std::size_t i = 0U; i < material.textures.size(); ++i) {
                if (!active.test(first_texture + i))
                    continue;
                auto const& binding = material.textures[i];
                if (binding.texture == record.id && !binding.metallic_roughness && !valid_texture_slot(texture->compression, i)) {
                    throw std::invalid_argument("A material slot requires channels absent from this texture format.");
                }
                if (auto const& expression = binding.metallic_roughness;
                    expression && (binding.texture == record.id || expression->metallic_texture == record.id)) {
                    auto const& primary = binding.texture == record.id ? *texture : texture_source(db, binding.texture);
                    auto const* metallic = expression->metallic_texture == record.id ? texture
                                           : expression->metallic_texture            ? &texture_source(db, expression->metallic_texture)
                                                                                     : nullptr;
                    validate_roughness_sources(primary, metallic, *expression);
                }
            }
        };
        for (auto id : db.references_to(record.id)) {
            auto const& other = *db.find(id);
            if (auto const* material = other.get<MaterialAsset>()) {
                check_usage(*material, all_parameters);
            }
            if (auto const* instance = other.get<MaterialInstanceAsset>()) {
                check_usage(instance->overrides, instance->overridden);
            }
        }
    }
}

bool dependency_reaches(AssetDatabase const& db, AssetRecord const& record, AssetId const target) {
    auto                                     frontier = record.dependencies();
    std::unordered_set<AssetId, AssetIdHash> visited;
    while (!frontier.empty()) {
        auto const id = frontier.back();
        frontier.pop_back();
        if (id == target) {
            return true;
        }
        if (auto const* child = db.find(id); child != nullptr && visited.insert(id).second) {
            auto const grandchildren = child->dependencies();
            static_cast<void>(frontier.insert(frontier.end(), grandchildren.begin(), grandchildren.end()));
        }
    }
    return false;
}

void check_metadata(AssetRecord const& record) {
    if (!record.id || !record.has_payload() || record.revision == 0U) {
        throw std::runtime_error("Invalid asset record identity.");
    }
    check_text(record.name, "An asset needs a single-line name.");
    if (record.name.find_first_of("/\\") != std::string::npos) {
        throw std::invalid_argument("Use Move to put an asset in a different folder.");
    }
    if (record.folder != normalized_folder(record.folder)) {
        throw std::runtime_error("Invalid asset folder.");
    }
    if (!record.source_key.empty()) {
        if (record.source.empty()) {
            throw std::invalid_argument("An import key requires an import source.");
        }
        check_text(record.source_key, "An import key must fit on one line.");
    }
    if (record.import_provenance && (record.source.empty() || record.source_key.empty() || !record.import_provenance->group ||
                                     record.import_provenance->importer.empty() || record.import_provenance->importer_version == 0U ||
                                     record.import_provenance->original_source.empty())) {
        throw std::invalid_argument("Import provenance requires a source, object key, importer and group.");
    }
}

std::uint64_t next_revision(std::uint64_t const current) {
    if (current == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Asset revision exhausted.");
    }
    return current + 1U;
}
} // namespace

std::vector<std::uint8_t> terrain_paint_effective_weights(PaintedMeshSurface const& paint, TerrainSource const* terrain) {
    auto       weights = paint.weights;
    auto const size = static_cast<std::size_t>(paint.columns) * paint.rows;
    if (paint.columns < 2U || paint.rows < 2U || (!paint.weights.empty() && paint.weights.size() != size) ||
        (!paint.override_weights.empty() && paint.override_weights.size() != size) ||
        !(paint.slope_low_degrees >= 0.F && paint.slope_high_degrees <= 90.F && paint.slope_low_degrees < paint.slope_high_degrees))
        throw std::invalid_argument("Invalid terrain paint grid or slope thresholds.");
    if (paint.slope_enabled && terrain) {
        auto const count = static_cast<std::size_t>(paint.columns) * paint.rows;
        weights.resize(count);
        auto const height = [&](unsigned x, unsigned z) {
            return terrain->heights.empty()
                       ? 0.F
                       : terrain->heights[static_cast<std::size_t>(z) * terrain->columns + x] * terrain->height_scale_m;
        };
        for (unsigned z = 0; z < paint.rows; ++z) {
            for (unsigned x = 0; x < paint.columns; ++x) {
                unsigned const tx =
                    static_cast<unsigned>(std::lround(static_cast<double>(x) * (terrain->columns - 1U) / (paint.columns - 1U)));
                unsigned const tz = static_cast<unsigned>(std::lround(static_cast<double>(z) * (terrain->rows - 1U) / (paint.rows - 1U)));
                auto const     left = tx == 0 ? 0U : tx - 1U, right = std::min(tx + 1U, terrain->columns - 1U);
                auto const     top = tz == 0 ? 0U : tz - 1U, bottom = std::min(tz + 1U, terrain->rows - 1U);
                auto const     derivative = [&](unsigned side, unsigned index, bool first, bool last, float low, float high, float step) {
                    if (first && !terrain->halo[side].empty()) {
                        low = terrain->halo[side][index] * terrain->height_scale_m;
                        first = false;
                    }
                    if (last && !terrain->halo[side + 1U].empty()) {
                        high = terrain->halo[side + 1U][index] * terrain->height_scale_m;
                        last = false;
                    }
                    return (high - low) / ((first || last ? 1.F : 2.F) * step);
                };
                float const dx = derivative(0U, tz, left == tx, right == tx, height(left, tz), height(right, tz),
                                            terrain->width_m / (terrain->columns - 1U));
                float const dz = derivative(2U, tx, top == tz, bottom == tz, height(tx, top), height(tx, bottom),
                                            terrain->depth_m / (terrain->rows - 1U));
                float const degrees = std::atan(std::hypot(dx, dz)) * (180.F / 3.14159265358979323846F);
                float const t =
                    std::clamp((degrees - paint.slope_low_degrees) / (paint.slope_high_degrees - paint.slope_low_degrees), 0.F, 1.F);
                float const automatic = t * t * (3.F - 2.F * t);
                auto const  i = static_cast<std::size_t>(z) * paint.columns + x;
                float const alpha = paint.override_weights.empty() ? 0.F : paint.override_weights[i] / 255.F;
                float const manual = paint.weights.empty() ? 0.F : paint.weights[i] / 255.F;
                weights[i] = static_cast<std::uint8_t>(std::lround(255.F * (automatic * (1.F - alpha) + manual * alpha)));
            }
        }
        if (std::ranges::none_of(weights, [](auto v) { return v != 0U; }))
            weights.clear();
    }
    return weights;
}

void rebuild_painted_mesh_mask(PaintedMeshSurface& paint, TerrainSource const* terrain) {
    auto const weights = terrain_paint_effective_weights(paint, terrain);
    if (weights.empty())
        paint.mask.reset();
    else
        paint.mask = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_grayscale_tga({paint.columns, paint.rows}, weights)});
}

void rebuild_painted_mesh_modifiers(PaintedMeshModifiers& modifiers) {
    if (modifiers.rgba.empty())
        modifiers.image.reset();
    else
        modifiers.image =
            std::make_shared<ImageAsset const>(ImageAsset{platform::encode_rgba_tga({modifiers.columns, modifiers.rows}, modifiers.rgba)});
}

std::optional<SharedCollisionGeometry> shared_collision_geometry(StaticMeshAsset const& asset) {
    auto collision = require_collision(asset);
    if (!collision)
        return std::nullopt;
    auto result = collision->geometry;
    if (asset.collision == SharedCollision::Bounds)
        result.triangles.clear();
    return result;
}

std::string_view asset_kind_name(AssetKind kind) {
    constexpr std::array<std::string_view, 8U> names{"Static Mesh",         "Material", "Material Instance", "Texture 2D",
                                                     "Environment Texture", "Scene",    "Animation Set",     "Terrain"};
    return names.at(static_cast<std::size_t>(kind));
}

static AssetKind payload_kind(AssetPayload const& payload) {
    auto const* mesh = std::get_if<StaticMeshAsset>(&payload);
    return mesh && mesh->terrain ? AssetKind::Terrain : static_cast<AssetKind>(payload.index());
}

DeferredAssetPayload::DeferredAssetPayload(AssetKind const asset_kind, std::vector<AssetId> asset_dependencies, Loader loader,
                                           std::optional<TextureCompression> compression)
    : kind(asset_kind), dependencies(std::move(asset_dependencies)), texture_compression(compression), loader_(std::move(loader)) {
    // Match the canonical dependency list produced by AssetRecord::dependencies.
    if (!std::ranges::is_sorted(dependencies) || std::ranges::adjacent_find(dependencies) != dependencies.end())
        throw std::invalid_argument("Indexed asset dependencies must be sorted and unique.");
}

std::shared_ptr<AssetPayload const> const& DeferredAssetPayload::data() const {
    std::call_once(load_once_, [this] {
        try {
            auto value = loader_();
            if (!value || payload_kind(*value) != kind) {
                throw std::runtime_error("Asset payload does not match its indexed type.");
            }
            check_payload(*value);
            AssetRecord decoded;
            decoded.payload = value;
            if (decoded.dependencies() != dependencies || (texture_compression && decoded.texture_compression() != *texture_compression)) {
                throw std::runtime_error("Asset payload does not match its indexed metadata.");
            }
            data_ = std::move(value);
        } catch (...) {
            load_error_ = std::current_exception();
        }
        loader_ = {};
    });
    if (load_error_) {
        std::rethrow_exception(load_error_);
    }
    return data_;
}

AssetKind AssetRecord::kind() const {
    if (is_deferred()) {
        return deferred_payload->kind;
    }
    if (!payload) {
        throw std::logic_error("The asset has no payload.");
    }
    return payload_kind(*payload);
}

TextureCompression AssetRecord::texture_compression() const {
    if (is_deferred() && deferred_payload->texture_compression) {
        return *deferred_payload->texture_compression;
    }
    auto const* texture = get<Texture2DAsset>();
    if (texture == nullptr) {
        throw std::invalid_argument("Material texture is not a 2D texture asset.");
    }
    return texture->compression;
}

std::shared_ptr<AssetPayload const> const& AssetRecord::payload_data() const { return is_deferred() ? deferred_payload->data() : payload; }

bool AssetRecord::shares_payload(AssetRecord const& other) const {
    return payload || other.payload ? payload == other.payload : deferred_payload == other.deferred_payload;
}

std::vector<AssetId> AssetRecord::dependencies() const {
    if (is_deferred()) {
        return deferred_payload->dependencies;
    }
    std::vector<AssetId> ids;
    auto const           textures = [&](MaterialAsset const& material, MaterialMask const& active) {
        for (std::size_t i = 0U; i < material.textures.size(); ++i) {
            if (active.test(first_texture + i)) {
                auto const& binding = material.textures[i];
                ids.push_back(binding.texture);
                if (binding.metallic_roughness)
                    ids.push_back(binding.metallic_roughness->metallic_texture);
            }
        }
    };
    if (auto const* mesh = get<StaticMeshAsset>()) {
        if (mesh->paint) {
            ids.push_back(mesh->paint->material);
        }
        for (auto const& layer : mesh->paint_layers)
            ids.push_back(layer.material);
        for (auto const& slot : mesh->slots) {
            ids.push_back(slot.material);
        }
        for (auto const& variant : mesh->variants) {
            for (auto const& binding : variant.materials) {
                ids.push_back(binding.material);
            }
        }
    } else if (auto const* material = get<MaterialAsset>()) {
        textures(*material, all_parameters);
    } else if (auto const* instance = get<MaterialInstanceAsset>()) {
        ids.push_back(instance->parent);
        textures(instance->overrides, instance->overridden);
    } else if (auto const* source = get<SceneAsset>()) {
        ids = scene::graph_asset_references(source->graph);
    } else if (auto const* animation = get<AnimationSetAsset>()) {
        ids = animation->materials;
    }
    static_cast<void>(std::erase(ids, AssetId{}));
    std::ranges::sort(ids);
    auto const duplicates = std::ranges::unique(ids);
    static_cast<void>(ids.erase(duplicates.begin(), duplicates.end()));
    return ids;
}

AssetRecord const* AssetDatabase::find(AssetId const id) const {
    auto const index = index_->indices.find(id);
    return index == index_->indices.end() ? engine_asset(id) : &at(index->second);
}

AssetRecord const* AssetDatabase::find(std::filesystem::path const& source, std::string_view const source_key) const {
    if (source.empty()) {
        return nullptr;
    }
    auto const [first, last] = index_->source_keys.equal_range(std::string(source_key));
    if (first == last) {
        return nullptr;
    }
    auto const path = normalized_source(source);
    for (auto candidate = first; candidate != last; ++candidate) {
        auto const* record = find(candidate->second);
        if (record && matches_source(record->source, path)) {
            return record;
        }
    }
    return nullptr;
}

AssetRecord const& AssetDatabase::require(AssetId const id) const {
    if (auto const* record = find(id)) {
        return *record;
    }
    throw std::invalid_argument(std::format("No asset has ID {}.", asset_id_string(id)));
}

void AssetDatabase::check_edit(AssetRecord const& record, bool check_source) const {
    if (reserved_engine_id(record.id)) {
        throw std::invalid_argument("Engine Content is read-only. Duplicate into the project to edit.");
    }
    check_metadata(record);
    if (auto const* original = find(record.id); original == nullptr || !original->shares_payload(record)) {
        check_payload(*record.payload_data());
        check_dependencies(*this, record);
        if (dependency_reaches(*this, record, record.id)) {
            throw std::invalid_argument("Asset dependencies cannot contain cycles.");
        }
    }
    auto const [first_name, last_name] = index_->names.equal_range(record.name);
    for (auto candidate = first_name; candidate != last_name; ++candidate) {
        auto const* other = find(candidate->second);
        if (other && other->id != record.id && other->folder == record.folder) {
            throw std::invalid_argument("An asset with that name already exists in this folder.");
        }
    }
    if (!check_source || record.source.empty())
        return;
    auto const [first, last] = index_->source_keys.equal_range(record.source_key);
    std::optional<std::filesystem::path> path;
    for (auto candidate = first; candidate != last; ++candidate) {
        if (candidate->second == record.id)
            continue;
        if (!path)
            path = normalized_source(record.source);
        if (matches_source(require(candidate->second).source, *path))
            throw std::invalid_argument("That import source is already registered under the same import key.");
    }
}

AssetDatabase AssetDatabase::from_records(std::span<AssetRecord const> records) {
    AssetDatabase database;
    for (auto const& record : records) {
        database.insert(record);
    }
    database.validate();
    return database;
}

void AssetDatabase::insert(AssetRecord record) {
    if (reserved_engine_id(record.id)) {
        throw std::invalid_argument("Engine Content is read-only. Duplicate into the project to edit.");
    }
    check_metadata(record);
    auto const dependencies = record.dependencies();
    detach_index();
    auto const [index, added] = index_->indices.emplace(record.id, size_);
    if (!added) {
        throw std::runtime_error("Duplicate asset identity.");
    }
    auto name_added = index_->names.end();
    auto source_added = index_->source_keys.end();
    bool appended = false;
    try {
        name_added = index_->names.emplace(record.name, record.id);
        if (!record.source.empty()) {
            source_added = index_->source_keys.emplace(record.source_key, record.id);
        }
        if (size_ % page_size == 0) {
            pages_.push_back(std::make_shared<Page>());
        } else if (pages_.back().use_count() != 1) {
            pages_.back() = std::make_shared<Page>(*pages_.back());
        }
        pages_.back()->push_back(std::move(record));
        appended = true;
        update_references(index->first, {}, dependencies);
        ++size_;
    } catch (...) {
        if (appended)
            pages_.back()->pop_back();
        if (!pages_.empty() && pages_.back()->empty())
            pages_.pop_back();
        if (name_added != index_->names.end()) {
            index_->names.erase(name_added);
        }
        if (source_added != index_->source_keys.end()) {
            index_->source_keys.erase(source_added);
        }
        static_cast<void>(index_->indices.erase(index));
        throw;
    }
}

namespace {
// Warm edited geometry without materializing deferred catalog entries.
// Immutable asset revisions retain their own shared result on publication.
void prepare_collision(AssetPayload const& payload) {
    auto const* mesh = std::get_if<StaticMeshAsset>(&payload);
    if (mesh && !mesh->terrain && mesh->collision != SharedCollision::None) {
        static_cast<void>(assets::request_collision(*mesh));
    }
}
} // namespace

AssetId AssetDatabase::create(std::string name, AssetPayload payload, std::filesystem::path folder, std::filesystem::path const& source,
                              std::string source_key, std::optional<ImportProvenance> import_provenance) {
    return create_with_id(new_asset_id(), std::move(name), std::move(payload), std::move(folder), source, std::move(source_key),
                          std::move(import_provenance));
}

AssetId AssetDatabase::create_with_id(AssetId const id, std::string name, AssetPayload payload, std::filesystem::path folder,
                                      std::filesystem::path const& source, std::string source_key,
                                      std::optional<ImportProvenance> import_provenance) {
    if (!id) {
        throw std::invalid_argument("An asset needs a nonempty persistent ID.");
    }
    if (find(id)) {
        throw std::invalid_argument("An asset with that persistent ID already exists.");
    }
    AssetRecord record{.id = id,
                       .name = std::move(name),
                       .folder = normalized_folder(std::move(folder)),
                       .source = normalized_source(source),
                       .source_key = std::move(source_key),
                       .revision = 1U,
                       .payload = std::make_shared<AssetPayload>(std::move(payload)),
                       .deferred_payload = {},
                       .import_provenance = std::move(import_provenance)};
    check_edit(record);
    prepare_collision(*record.payload);
    insert(std::move(record));
    return id;
}

namespace {
void validate_material_descendants(AssetDatabase const& database, AssetId id) {
    std::vector descendants{id};
    for (std::size_t index = 0; index < descendants.size(); ++index) {
        for (auto const referrer : database.references_to(descendants[index])) {
            if (database.find(referrer)->kind() == AssetKind::MaterialInstance) {
                static_cast<void>(database.resolve_authored_material(referrer));
                descendants.push_back(referrer);
            }
        }
    }
}
} // namespace

void AssetDatabase::replace(AssetId const id, AssetPayload payload) {
    auto record = require(id);
    if (record.kind() != payload_kind(payload)) {
        throw std::invalid_argument("An existing asset cannot change type.");
    }
    if (auto* mesh = std::get_if<StaticMeshAsset>(&payload)) {
        // Undo snapshots retain their own cook. Slot and material edits can
        // keep sharing the original as long as geometry and policy match.
        auto previous = record.payload ? std::get_if<StaticMeshAsset>(record.payload.get()) : nullptr;
        if (!previous || mesh->collision != previous->collision || mesh->collision_padding_m != previous->collision_padding_m ||
            !std::ranges::equal(mesh->primitives, previous->primitives, {}, &StaticMeshPrimitive::mesh, &StaticMeshPrimitive::mesh))
            mesh->collision_cache = make_collision_cache();
        else
            mesh->collision_cache = previous->collision_cache;
    }
    record.revision = next_revision(record.revision);
    record.payload = std::make_shared<AssetPayload>(std::move(payload));
    record.deferred_payload.reset();
    check_edit(record, false);
    prepare_collision(*record.payload);
    auto&      previous = writable(index_->indices.at(id));
    bool const recheck_instances = is_material(record.kind()) && changes_hair_optics(previous, record);
    update_references(id, previous.dependencies(), record.dependencies());
    std::swap(previous, record);
    if (recheck_instances) {
        try {
            validate_material_descendants(*this, id);
        } catch (...) {
            update_references(id, previous.dependencies(), record.dependencies());
            std::swap(previous, record);
            throw;
        }
    }
}

void AssetDatabase::set_import_source(AssetId id, std::filesystem::path const& source, ImportProvenance provenance) {
    auto       record = require(id);
    auto const path = normalized_source(source);
    if (record.source == path && record.import_provenance == provenance) {
        return;
    }
    record.source = path;
    record.import_provenance = std::move(provenance);
    record.revision = next_revision(record.revision);
    check_edit(record);
    detach_index();
    if (require(id).source.empty() && !record.source.empty()) {
        index_->source_keys.emplace(record.source_key, id);
    }
    writable(index_->indices.at(id)) = std::move(record);
}

void AssetDatabase::rename(AssetId const id, std::string name) {
    auto record = require(id);
    if (record.name == name) {
        return;
    }
    auto const previous_name = record.name;
    record.name = std::move(name);
    check_edit(record);
    detach_index();
    index_->names.emplace(record.name, id);
    writable(index_->indices.at(id)) = std::move(record);
    auto const [first, last] = index_->names.equal_range(previous_name);
    for (auto entry = first; entry != last; ++entry) {
        if (entry->second == id) {
            index_->names.erase(entry);
            break;
        }
    }
}

void AssetDatabase::move(AssetId const id, std::filesystem::path folder) {
    auto record = require(id);
    auto target = normalized_folder(std::move(folder));
    if (record.folder == target) {
        return;
    }
    record.folder = std::move(target);
    check_edit(record);
    writable(index_->indices.at(id)) = std::move(record);
}

AssetId AssetDatabase::duplicate(AssetId const id, std::string name) {
    auto copy = require(id);
    copy.id = new_asset_id();
    copy.name = std::move(name);
    copy.source.clear();
    copy.source_key.clear();
    copy.import_provenance.reset();
    copy.revision = 1U;
    check_edit(copy);
    auto const duplicate_id = copy.id;
    insert(std::move(copy));
    return duplicate_id;
}

void AssetDatabase::detach_index() {
    if (index_.use_count() != 1)
        index_ = std::make_shared<Index>(*index_);
}

AssetRecord& AssetDatabase::writable(std::size_t i) {
    auto& page = pages_[i / page_size];
    if (page.use_count() != 1)
        page = std::make_shared<Page>(*page);
    return (*page)[i % page_size];
}

void AssetDatabase::update_references(AssetId owner, std::span<AssetId const> before, std::span<AssetId const> after) {
    auto edit = [&](AssetId id) -> Incoming& {
        auto& shard = incoming_[AssetIdHash{}(id) % incoming_.size()];
        if (!shard)
            shard = std::make_shared<Incoming>();
        else if (shard.use_count() != 1)
            shard = std::make_shared<Incoming>(*shard);
        return *shard;
    };
    // Detach and reserve before modifying any edge. A failed allocation leaves
    // the previous graph intact, even when an edit spans several shards.
    for (auto id : before)
        if (!std::ranges::binary_search(after, id))
            static_cast<void>(edit(id));
    for (auto id : after)
        if (!std::ranges::binary_search(before, id)) {
            auto& refs = edit(id)[id];
            if (refs.size() == refs.capacity())
                refs.reserve(refs.size() * 2 + 1);
        }
    for (auto id : before)
        if (!std::ranges::binary_search(after, id)) {
            auto& shard = edit(id);
            auto& refs = shard.at(id);
            std::erase(refs, owner);
            if (refs.empty())
                shard.erase(id);
        }
    for (auto id : after)
        if (!std::ranges::binary_search(before, id))
            edit(id)[id].push_back(owner);
}

std::vector<AssetId> AssetDatabase::references_to(AssetId id) const {
    auto const& shard = incoming_[AssetIdHash{}(id) % incoming_.size()];
    if (!shard || !shard->contains(id))
        return {};
    auto result = shard->at(id);
    std::ranges::sort(result, {}, [&](AssetId key) { return index_->indices.at(key); });
    return result;
}

namespace {
void erase_key(auto& lookup, std::string const& key, AssetId id) {
    auto const [first, last] = lookup.equal_range(key);
    for (auto entry = first; entry != last; ++entry) {
        if (entry->second == id) {
            lookup.erase(entry);
            break;
        }
    }
}
} // namespace

void AssetDatabase::erase(AssetId const id) {
    if (!references_to(id).empty())
        throw std::invalid_argument("Assets that are still referenced cannot be deleted.");
    remove_records({&id, 1});
}

void AssetDatabase::remove_records(std::span<AssetId const> ids) {
    if (ids.empty())
        return;
    detach_index();
    auto first = size_;
    for (auto id : ids) {
        if (reserved_engine_id(id))
            throw std::invalid_argument("Engine Content is read-only. Duplicate into the project to edit.");
        auto const& record = require(id);
        first = std::min(first, index_->indices.at(id));
        update_references(id, record.dependencies(), {});
        erase_key(index_->names, record.name, id);
        erase_key(index_->source_keys, record.source_key, id);
        index_->indices.erase(id);
    }
    // Preserve catalog order, compacting the affected suffix once per batch.
    auto output = first;
    for (auto i = first; i < size_; ++i) {
        auto entry = index_->indices.find(at(i).id);
        if (entry == index_->indices.end())
            continue;
        writable(output) = at(i);
        entry->second = output++;
    }
    size_ = output;
    pages_.resize((size_ + page_size - 1) / page_size);
    if (size_ % page_size) {
        static_cast<void>(writable(size_ - 1));
        pages_.back()->resize(size_ % page_size);
    }
}

bool AssetDatabase::set_material_parameter(AssetId const id, std::string_view const property_name,
                                           std::optional<std::string_view> const& value) {
    auto const property = find_property(property_name);
    auto const slot = static_cast<std::size_t>(property);
    if (is_material_texture(property)) {
        throw std::invalid_argument("Select an asset binding to edit this texture property.");
    }
    auto const evaluate = [&](std::string_view text) {
        auto const first = text.find_first_not_of(" \t\n\r");
        if (first != std::string_view::npos && text[first] == '{') {
            return evaluate_material_graph(resolve_material(id), property, text);
        }
        return parse_material_parameter(property, text);
    };
    auto const& record = require(id);
    if (auto const* material = record.get<MaterialAsset>()) {
        auto       replacement = *material;
        auto const next = value ? evaluate(*value) : material_property_value(SurfaceMaterial{}, property);
        bool       changed = material_detail::set_value(replacement.surface, property, next);
        auto       state = edit_import_material(record, replacement, material_properties[slot].name, !value);
        if (!value && state) {
            auto const restored = material_property_value(replacement.surface, property);
            replacement = *material;
            changed = material_detail::set_value(replacement.surface, property, restored);
        }
        if (!changed && (!state || *state == record.import_provenance->import_state)) {
            return false;
        }
        replace(id, std::move(replacement));
        if (state) {
            writable(index_->indices.at(id)).import_provenance->import_state = std::move(*state);
        }
    } else if (auto const* instance = record.get<MaterialInstanceAsset>()) {
        auto replacement = *instance;
        if (value) {
            auto const next = evaluate(*value);
            if (bool const changed = material_detail::set_value(replacement.overrides.surface, property, next);
                !changed && replacement.overridden.test(slot)) {
                return false;
            }
            static_cast<void>(replacement.overridden.set(slot));
        } else {
            if (!replacement.overridden.test(slot)) {
                return false;
            }
            static_cast<void>(replacement.overridden.reset(slot));
        }
        replace(id, std::move(replacement));
    } else {
        throw std::invalid_argument("This asset has no material parameters.");
    }
    return true;
}

void AssetDatabase::set_material_texture(AssetId const id, std::string_view const property_name,
                                         std::optional<AssetTextureBinding> const& binding) {
    auto const slot = static_cast<std::size_t>(find_property(property_name));
    if (!is_material_texture(static_cast<MaterialProperty>(slot))) {
        throw std::invalid_argument("Select a material texture property.");
    }
    auto const& record = require(id);
    auto const  assignment = binding.value_or(AssetTextureBinding{});
    if (auto const* material = record.get<MaterialAsset>()) {
        auto replacement = *material;
        replacement.textures[slot - first_texture] = assignment;
        auto state = edit_import_material(record, replacement, material_properties[slot].name, !binding);
        if (material->textures[slot - first_texture] == replacement.textures[slot - first_texture] &&
            (!state || *state == record.import_provenance->import_state)) {
            return;
        }
        replace(id, std::move(replacement));
        if (state) {
            writable(index_->indices.at(id)).import_provenance->import_state = std::move(*state);
        }
    } else if (auto const* instance = record.get<MaterialInstanceAsset>()) {
        if (instance->overridden.test(slot) == binding.has_value() &&
            (!binding.has_value() || instance->overrides.textures[slot - first_texture] == assignment)) {
            return;
        }
        auto replacement = *instance;
        static_cast<void>(replacement.overridden.set(slot, binding.has_value()));
        replacement.overrides.textures[slot - first_texture] = assignment;
        replace(id, std::move(replacement));
    } else {
        throw std::invalid_argument("This asset has no material textures.");
    }
}

MaterialAsset AssetDatabase::resolve_authored_material(AssetId const id, MaterialSources* sources) const {
    if (sources)
        *sources = {};
    if (!id) {
        return {};
    }
    std::vector<AssetRecord const*> inheritance;
    auto*                           record = &require(id);
    while (auto const* instance = record->get<MaterialInstanceAsset>()) {
        if (inheritance.size() == size_) {
            throw std::runtime_error("Cyclic material inheritance.");
        }
        inheritance.push_back(record);
        record = &require(instance->parent);
    }
    auto const* material = record->get<MaterialAsset>();
    if (material == nullptr) {
        throw std::invalid_argument("The asset is not a material.");
    }
    auto effective = *material;
    if (sources) {
        sources->chain.push_back(record->id);
        sources->properties.fill(record->id);
    }
    for (auto const layer : std::views::reverse(inheritance)) {
        auto const& instance = *layer->get<MaterialInstanceAsset>();
        if (sources)
            sources->chain.push_back(layer->id);
        for (auto const i : std::views::iota(std::size_t{0U}, material_property_count)) {
            if (!instance.overridden.test(i)) {
                continue;
            }
            if (sources)
                sources->properties[i] = layer->id;
            if (is_material_texture(static_cast<MaterialProperty>(i))) {
                effective.textures[i - first_texture] = instance.overrides.textures[i - first_texture];
            } else {
                auto const property = static_cast<MaterialProperty>(i);
                auto const value = material_property_value(instance.overrides.surface, property);
                static_cast<void>(material_detail::set_value(effective.surface, property, value));
            }
        }
    }
    validate_material_parameters(effective.surface);
    return effective;
}

namespace {
TextureBinding mapped_texture(auto const& texture, TextureMapping const& mapping, TextureCompression compression) {
    return {.image = texture.image,
            .texcoord = mapping.texcoord,
            .address_u = mapping.address_u,
            .address_v = mapping.address_v,
            .color_space = texture.color_space,
            .compression = compression,
            .generate_mips = texture.generate_mips,
            .max_dimension = texture.max_dimension,
            .transform = mapping.transform,
            .sampling = mapping.sampling};
}

void resolve_inputs(SurfaceMaterial& surface, TextureBinding primary, TextureBinding metallic, MetallicRoughnessChannels channels,
                    bool independent) {
    primary.color_space = TextureColorSpace::Linear;
    if (metallic.image && separate_inputs(primary, metallic, independent || primary.compression != metallic.compression)) {
        primary.image = metallic_roughness_image(primary.image, {}, {channels.roughness, RoughnessChannel::One, channels.invert_roughness});
        metallic.image = metallic_roughness_image(metallic.image, {}, {RoughnessChannel::One, channels.metallic, false});
        metallic.color_space = TextureColorSpace::Linear;
    } else {
        primary.image = metallic_roughness_image(primary.image, metallic.image, channels);
        metallic = {};
    }
    surface.metallic_roughness_texture = std::move(primary);
    surface.metallic_texture = std::move(metallic);
}
}

void resolve_metallic_roughness(SurfaceMaterial& surface, ModelMetallicRoughnessExpression const& expression) {
    auto const& p = expression.primary;
    auto        metallic = mapped_texture(p, expression.metallic_mapping.value_or(texture_mapping(p)), p.compression);
    metallic.image = expression.metallic;
    resolve_inputs(surface, p, metallic, expression.channels, expression.metallic_mapping.has_value());
}

SurfaceMaterial AssetDatabase::resolve_material(AssetId const id) const {
    auto material = resolve_authored_material(id);
    for (std::size_t i = 0U; i < material.textures.size(); ++i) {
        auto const&    source = material.textures[i];
        TextureBinding binding{};
        if (source.texture) {
            auto const& texture = texture_source(*this, source.texture);
            auto const  mapping = texture_mapping(source);
            binding = mapped_texture(texture, mapping, texture.compression);
            if (auto const& recipe = source.metallic_roughness) {
                binding.compression = recipe->product_format(texture.compression);
                TextureBinding metallic{};
                if (recipe->metallic_texture) {
                    auto const& other = texture_source(*this, recipe->metallic_texture);
                    metallic = mapped_texture(other, recipe->metallic_mapping.value_or(mapping), recipe->product_format(other.compression));
                }
                resolve_inputs(material.surface, binding, metallic, recipe->channels, recipe->metallic_mapping.has_value());
                continue;
            }
        }
        if (!valid_texture_slot(binding.compression, i)) {
            throw std::invalid_argument("BC4/BC5 texture channel layout is incompatible with this material binding.");
        }
        material_detail::set_texture_binding(material.surface, static_cast<MaterialProperty>(first_texture + i), binding);
    }
    return material.surface;
}

void AssetDatabase::validate_authored_material_geometry(MeshAsset const& mesh, MaterialAsset const& material) const {
    for (std::size_t i = 0; i < material.textures.size(); ++i) {
        auto const& binding = material.textures[i];
        if (!binding.texture) {
            continue;
        }
        if (!binding.metallic_roughness && !valid_texture_slot(require(binding.texture).texture_compression(), i)) {
            throw std::invalid_argument("BC4/BC5 texture channel layout is incompatible with this material binding.");
        }
        validate_texture_mapping(mesh, static_cast<MaterialProperty>(first_texture + i), binding.texcoord, binding.address_u,
                                 binding.address_v);
        if (binding.metallic_roughness && binding.metallic_roughness->metallic_mapping) {
            auto const& mapping = *binding.metallic_roughness->metallic_mapping;
            validate_texture_mapping(mesh, MaterialProperty::MetallicRoughnessTexture, mapping.texcoord, mapping.address_u,
                                     mapping.address_v);
        }
    }
}

std::vector<AssetId> AssetDatabase::change_candidates(AssetDatabase const& previous) const {
    std::vector<AssetId> ids;
    for (std::size_t i = 0; i < pages_.size(); ++i) {
        if (i < previous.pages_.size() && pages_[i] == previous.pages_[i])
            continue;
        for (auto const& r : *pages_[i])
            ids.push_back(r.id);
    }
    if (index_ != previous.index_) {
        for (auto const& r : previous.records())
            if (!find(r.id))
                ids.push_back(r.id);
    }
    return ids;
}

AssetDatabase AssetDatabase::with_changes(std::span<AssetRecord const> edits, std::span<AssetId const> removed) const {
    auto result = *this;
    result.remove_records(removed);
    std::vector<AssetId>                     ids(removed.begin(), removed.end());
    std::unordered_set<AssetId, AssetIdHash> seen(removed.begin(), removed.end());
    for (auto const& edit : edits) {
        check_metadata(edit);
        if (!seen.insert(edit.id).second)
            throw std::invalid_argument("Duplicate asset in transaction.");
        ids.push_back(edit.id);
        auto const* old = result.find(edit.id);
        if (!old) {
            result.insert(edit);
            continue;
        }
        if (reserved_engine_id(edit.id) || old->kind() != edit.kind())
            throw std::invalid_argument("An existing project asset must retain its type.");
        if (old->name != edit.name) {
            result.detach_index();
            erase_key(result.index_->names, old->name, edit.id);
            result.index_->names.emplace(edit.name, edit.id);
        }
        if (old->source_key != edit.source_key || old->source.empty() != edit.source.empty()) {
            result.detach_index();
            erase_key(result.index_->source_keys, old->source_key, edit.id);
            if (!edit.source.empty())
                result.index_->source_keys.emplace(edit.source_key, edit.id);
        }
        result.update_references(edit.id, old->dependencies(), edit.dependencies());
        result.writable(result.index_->indices.at(edit.id)) = edit;
    }
    // Validate the final state so swaps and references within the batch work.
    for (auto const& edit : edits) {
        auto const* old = find(edit.id);
        result.check_edit(edit, !old || old->source != edit.source || old->source_key != edit.source_key);
    }
    result.validate_changes(ids);
    for (auto const& edit : edits) {
        auto const* old = find(edit.id);
        if (old && !old->shares_payload(edit) && is_material(edit.kind()) && changes_hair_optics(*old, edit))
            validate_material_descendants(result, edit.id);
    }
    return result;
}

namespace {
void validate_record(AssetDatabase const& database, AssetRecord const& record) {
    if (record.is_deferred())
        check_dependency_ids(database, record);
    else {
        check_payload(*record.payload_data());
        check_dependencies(database, record);
    }
    if (dependency_reaches(database, record, record.id))
        throw std::invalid_argument("Asset dependencies cannot contain cycles.");
}
} // namespace

void AssetDatabase::validate_changes(std::span<AssetId const> ids) const {
    for (auto id : ids) {
        auto const* record = find(id);
        if (!record) {
            if (!references_to(id).empty())
                throw std::invalid_argument("Cannot remove a referenced asset.");
            continue;
        }
        validate_record(*this, *record);
    }
}

void AssetDatabase::validate() const {
    for (auto const& record : records()) {
        check_edit(record);
        validate_record(*this, record);
    }
}

namespace {
// The disk schema stores little-endian integers and one IEEE 754 value per
// float. It never persists C++ layouts, pointers or padding.
class AssetWriter {
public:
    explicit AssetWriter(std::ostream& stream) : stream_(stream) {}

    void raw(void const* data, std::size_t const size) {
        if (size != 0U && stream_.write(static_cast<char const*>(data), static_cast<std::streamsize>(size)).fail()) {
            throw std::runtime_error("Could not write the static mesh bulk data.");
        }
    }

    template <std::unsigned_integral T> void integer(T value) {
        std::array<std::uint8_t, sizeof(T)> bytes{};
        auto                                remaining = static_cast<std::uint64_t>(value);
        for (auto& byte : bytes) {
            byte = static_cast<std::uint8_t>(remaining & 0xffU);
            remaining >>= 8U;
        }
        raw(bytes.data(), bytes.size());
    }

    void count(std::size_t const value) {
        if (value > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error("An asset payload is too large.");
        }
        integer(static_cast<std::uint32_t>(value));
    }

    void boolean(bool const value) { integer(value ? std::uint8_t{1U} : std::uint8_t{0U}); }
    void number(float const value) { integer(std::bit_cast<std::uint32_t>(value)); }

    void text(std::string_view const value) {
        count(value.size());
        raw(value.data(), value.size());
    }

    template <class V> void vector(V const& value) {
        number(value.x);
        number(value.y);
        if constexpr (requires { value.z; }) {
            number(value.z);
        }
        if constexpr (requires { value.w; }) {
            number(value.w);
        }
    }

private:
    std::ostream& stream_;
};

class AssetReader {
public:
    AssetReader(std::istream& stream, std::uint64_t const size) : stream_(stream), remaining_(size) {}

    void raw(void* data, std::size_t const size) {
        if (size > remaining_ || (size != 0U && stream_.read(static_cast<char*>(data), static_cast<std::streamsize>(size)).fail())) {
            throw std::runtime_error("The static mesh bulk data is truncated.");
        }
        remaining_ -= size;
    }

    template <std::unsigned_integral T> T integer() {
        std::array<std::uint8_t, sizeof(T)> bytes{};
        raw(bytes.data(), bytes.size());
        std::uint64_t value = 0U;
        for (std::size_t i = 0U; i < bytes.size(); ++i) {
            value |= static_cast<std::uint64_t>(bytes[i]) << (i * 8U);
        }
        return static_cast<T>(value);
    }

    std::size_t count(std::size_t const minimum_size) {
        auto const count = integer<std::uint32_t>();
        if (count > remaining_ / minimum_size) {
            throw std::runtime_error("An asset count exceeds the available payload.");
        }
        return count;
    }

    bool boolean() {
        auto const value = integer<std::uint8_t>();
        if (value > 1U) {
            throw std::runtime_error("Invalid native asset boolean.");
        }
        return value == 1U;
    }

    float number() { return std::bit_cast<float>(integer<std::uint32_t>()); }

    std::string text() {
        std::string value(count(1U), '\0');
        raw(value.data(), value.size());
        return value;
    }

    template <class V> V vector() {
        V result{};
        result.x = number();
        result.y = number();
        if constexpr (requires { result.z; }) {
            result.z = number();
        }
        if constexpr (requires { result.w; }) {
            result.w = number();
        }
        return result;
    }

    [[nodiscard]] bool at_end() const { return remaining_ == 0U; }

private:
    std::istream& stream_;
    std::uint64_t remaining_;
};

// Encode ordered indices as a sequence. Triangle codecs may rotate
// corners, changing authored face correspondence and provoking vertices.
template <class T> void write_stream(AssetWriter& out, std::span<T const> values, size_t vertices) {
    if (values.size() > (1ULL << 30) / sizeof(T))
        throw std::length_error("Mesh stream exceeds the 1 GiB limit");
    out.count(values.size());
    if (values.empty())
        return;
    constexpr bool vertex = std::is_same_v<T, MeshVertex>;
    auto const     bound =
        vertex ? meshopt_encodeVertexBufferBound(values.size(), sizeof(T)) : meshopt_encodeIndexSequenceBound(values.size(), vertices);
    std::vector<unsigned char> data(bound);
    size_t                     size;
    if constexpr (vertex)
        size = meshopt_encodeVertexBuffer(data.data(), bound, values.data(), values.size(), sizeof(T));
    else
        size = meshopt_encodeIndexSequence(data.data(), bound, values.data(), values.size());
    if (!size)
        throw std::runtime_error("Mesh stream encoding failed");
    out.count(size);
    out.raw(data.data(), size);
}

template <class T, class A> void read_stream(AssetReader& in, std::vector<T, A>& values, size_t expected = 0) {
    auto const count = in.integer<uint32_t>();
    if (expected && expected != count)
        throw std::runtime_error("Invalid mesh chunk count.");
    if (!count)
        return;
    auto const bytes = in.count(1);
    if (expected && bytes > 2 * 65536)
        throw std::runtime_error("Oversized mesh chunk.");
    // Bound expansion before allocating. Constant vertex blocks can use
    // only the control bytes (one per four lanes per block).
    if (count > (1ULL << 30) / sizeof(T) || (sizeof(T) == 4 ? bytes < count : bytes * 1024ULL < count * uint64_t(sizeof(T))))
        throw std::runtime_error("Invalid mesh stream length");
    std::vector<unsigned char> data(bytes);
    in.raw(data.data(), bytes);
    values.resize(count);
    int status;
    if constexpr (std::is_same_v<T, MeshVertex>)
        status = meshopt_decodeVertexBuffer(values.data(), count, sizeof(T), data.data(), bytes);
    else
        status = meshopt_decodeIndexSequence(values.data(), count, sizeof(T), data.data(), bytes);
    if (status)
        throw std::runtime_error("Invalid compressed mesh data");
}

// V5 divides meshoptimizer streams at fixed decoded element boundaries.
// Each chunk is self-contained and only one compressed chunk is resident.
template <class T> constexpr size_t chunk_elements = 65536 / sizeof(T);
template <class T, class A> void write_chunks(AssetWriter& out, std::vector<T, A> const& values, size_t vertices, bool split) {
    std::span<T const> remaining(values);
    if (!split)
        return write_stream(out, remaining, vertices);
    out.count(values.size());
    while (!remaining.empty()) {
        auto chunk = remaining.first(std::min(remaining.size(), chunk_elements<T>));
        write_stream(out, chunk, vertices);
        remaining = remaining.subspan(chunk.size());
    }
}
template <class T, class A> void read_chunks(AssetReader& in, std::vector<T, A>& values, bool split) {
    if (!split)
        return read_stream(in, values);
    auto const total = in.integer<uint32_t>();
    if (total > (1ULL << 30) / sizeof(T))
        throw std::runtime_error("Invalid mesh element count.");
    std::vector<T> chunk;
    while (values.size() < total) {
        read_stream(in, chunk, std::min<size_t>(total - values.size(), chunk_elements<T>));
        values.insert(values.end(), chunk.begin(), chunk.end());
    }
}
void write_mesh_geometry(AssetWriter& out, MeshAsset const& mesh, bool compressed, bool split = false) {
    out.text(mesh.source_mesh_name);
    out.count(mesh.source_primitive_index);
    out.boolean(mesh.source_name_unique);
    out.integer(mesh.texcoord_mask);
    out.integer<std::uint8_t>(static_cast<std::uint8_t>(mesh.tangent_texcoord));
    out.vector(mesh.min);
    out.vector(mesh.max);
    if (compressed) {
        write_chunks(out, mesh.vertices, mesh.vertices.size(), split);
        write_chunks(out, mesh.indices, mesh.vertices.size(), split);
    } else {
        out.count(mesh.vertices.size());
        for (auto const& vertex : mesh.vertices) {
            out.vector(vertex.position);
            out.vector(vertex.normal);
            out.vector(vertex.uv);
            out.vector(vertex.tangent);
            out.vector(vertex.uv1);
            out.vector(vertex.color);
        }
        out.count(mesh.indices.size());
        for (auto const index : mesh.indices) {
            out.integer(index);
        }
    }
    out.boolean(mesh.recompute_deformed_normals);
    out.count(mesh.skin_vertices.size());
    for (auto const vertex : mesh.skin_vertices) {
        out.integer(vertex.first);
        out.integer(vertex.count);
    }
    out.count(mesh.skin_influences.size());
    for (auto const influence : mesh.skin_influences) {
        out.integer(influence.joint);
        out.number(influence.weight);
    }
    out.count(mesh.morph_targets.size());
    for (auto const& target : mesh.morph_targets) {
        out.text(target.name);
        for (auto const* stream : {&target.positions, &target.normals, &target.tangents}) {
            out.count(stream->size());
            for (auto const& delta : *stream) {
                out.vector(delta);
            }
        }
    }
    out.integer(static_cast<std::uint8_t>(mesh.topology));
    out.integer(static_cast<std::uint8_t>(mesh.shading));
}

std::shared_ptr<MeshAsset const> read_mesh_geometry(AssetReader& in, unsigned const version) {
    auto mesh = std::make_shared<MeshAsset>();
    mesh->source_mesh_name = in.text();
    mesh->source_primitive_index = in.integer<std::uint32_t>();
    mesh->source_name_unique = in.boolean();
    mesh->texcoord_mask = in.integer<std::uint8_t>();
    mesh->tangent_texcoord = in.integer<std::uint8_t>();
    mesh->min = in.vector<DirectX::XMFLOAT3>();
    mesh->max = in.vector<DirectX::XMFLOAT3>();
    if (version >= 4) {
        read_chunks(in, mesh->vertices, version == 5);
        read_chunks(in, mesh->indices, version == 5);
    } else {
        mesh->vertices.resize(in.count((version == 1U ? 14U : 18U) * sizeof(float)));
        for (auto& vertex : mesh->vertices) {
            vertex = {.position = in.vector<DirectX::XMFLOAT3>(),
                      .normal = in.vector<DirectX::XMFLOAT3>(),
                      .uv = in.vector<DirectX::XMFLOAT2>(),
                      .tangent = in.vector<DirectX::XMFLOAT4>(),
                      .uv1 = in.vector<DirectX::XMFLOAT2>()};
            if (version >= 2U) {
                vertex.color = in.vector<DirectX::XMFLOAT4>();
            }
        }
        mesh->indices.resize(in.count(4U));
        for (auto& index : mesh->indices) {
            index = in.integer<std::uint32_t>();
        }
    }
    if (version >= 3U) {
        mesh->recompute_deformed_normals = in.boolean();
        mesh->skin_vertices.resize(in.count(8U));
        for (auto& vertex : mesh->skin_vertices) {
            vertex.first = in.integer<std::uint32_t>();
            vertex.count = in.integer<std::uint32_t>();
        }
        mesh->skin_influences.resize(in.count(8U));
        for (auto& influence : mesh->skin_influences) {
            influence.joint = in.integer<std::uint32_t>();
            influence.weight = in.number();
        }
        mesh->morph_targets.resize(in.count(16U));
        for (auto& target : mesh->morph_targets) {
            target.name = in.text();
            for (auto* stream : {&target.positions, &target.normals, &target.tangents}) {
                stream->resize(in.count(12U));
                for (auto& delta : *stream) {
                    delta = in.vector<DirectX::XMFLOAT3>();
                }
            }
        }
        mesh->topology = static_cast<MeshTopology>(in.integer<std::uint8_t>());
        mesh->shading = static_cast<MeshShading>(in.integer<std::uint8_t>());
    }
    return mesh;
}
} // namespace

std::shared_ptr<MeshAsset const> decode_mesh_section(std::istream& input, std::uint64_t size, unsigned version, bool cutouts) {
    if (version != 3 && version != 5)
        throw std::runtime_error("Invalid indexed geometry version.");
    AssetReader reader(input, size);
    auto        mesh = read_mesh_geometry(reader, version);
    if (!reader.at_end())
        throw std::runtime_error("Unexpected section data.");
    validate_mesh_streams(*mesh, cutouts);
    return mesh;
}
static void write_geometry(std::ostream& output, StaticMeshAsset const& asset, bool compressed, std::vector<std::uint64_t>* offsets) {
    AssetWriter writer(output);
    writer.count(asset.primitives.size());
    for (auto const& primitive : asset.primitives) {
        if (!primitive.mesh) {
            throw std::invalid_argument("A static mesh primitive is missing geometry.");
        }
        validate_mesh_streams(*primitive.mesh, asset.terrain && !asset.terrain->cutout_cells.empty());
        if (offsets)
            offsets->push_back(static_cast<std::uint64_t>(output.tellp()));
        write_mesh_geometry(writer, *primitive.mesh, compressed, offsets != nullptr);
    }
}

void write_static_mesh_bulk(std::ostream& output, StaticMeshAsset const& asset, bool compressed) {
    write_geometry(output, asset, compressed, nullptr);
}
std::vector<std::uint64_t> write_indexed_geometry(std::ostream& output, StaticMeshAsset const& asset, bool compressed) {
    std::vector<std::uint64_t> offsets;
    write_geometry(output, asset, compressed, &offsets);
    offsets.push_back(static_cast<std::uint64_t>(output.tellp()));
    return offsets;
}
std::vector<std::shared_ptr<MeshAsset const>> read_static_mesh_bulk(std::istream& input, std::uint64_t const size, unsigned const version,
                                                                    bool allow_terrain_cutouts) {
    if (version != 1U && version != 2U && version != 3U && version != 4U && version != 5U) {
        throw std::runtime_error("Unsupported native mesh geometry version.");
    }
    AssetReader                                   reader(input, size);
    std::vector<std::shared_ptr<MeshAsset const>> meshes(reader.count(43U));
    for (auto& mesh : meshes) {
        mesh = read_mesh_geometry(reader, version);
        validate_mesh_streams(*mesh, allow_terrain_cutouts);
    }
    if (!reader.at_end()) {
        throw std::runtime_error("Unexpected trailing data in static mesh geometry.");
    }
    return meshes;
}
} // namespace tajs::assets
