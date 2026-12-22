#include "engine/assets/canonical_mesh.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/fbx.h"
#include "engine/assets/texture_product.h"
#include "engine/assets/fbx_animation.h"
#include "engine/assets/material_edit.h"
#include "engine/platform/image.h"
#include "engine/platform/import_scratch.h"
#include "engine/platform/dds_image.h"

#include <ufbx/ufbx.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tajs::assets {
namespace {
using Path = std::filesystem::path;
using DirectX::XMFLOAT2;
using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4X4;

constexpr std::size_t max_payload_bytes = 1ULL << 30;
constexpr std::size_t max_vertices = max_payload_bytes / sizeof(MeshVertex);
constexpr std::size_t max_indices = max_payload_bytes / sizeof(std::uint32_t);
constexpr std::size_t max_face_vertices = 4096;

std::string text(ufbx_string value) { return {value.data, value.length}; }

std::string path_text(Path const& path) {
    auto const encoded = path.generic_u8string();
    return {reinterpret_cast<char const*>(encoded.data()), encoded.size()};
}

std::string clean_name(ufbx_string value, std::string fallback) {
    auto result = text(value);
    return result.empty() || std::ranges::any_of(result, [](unsigned char c) { return c < 32; }) ? std::move(fallback) : result;
}

float finite(double value) {
    if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
        throw std::invalid_argument("FBX data contains a non-finite or unrepresentable native float value.");
    }
    return static_cast<float>(value);
}

float nonnegative(double value) {
    auto const result = finite(value);
    if (result < 0) {
        throw std::invalid_argument("FBX material values must be nonnegative.");
    }
    return result;
}

float unit(double value) {
    auto const result = nonnegative(value);
    if (result > 1) {
        throw std::invalid_argument("An FBX material factor is outside the native [0, 1] range.");
    }
    return result;
}

XMFLOAT3 color(ufbx_vec3 value, bool bounded = true, double factor = 1) {
    return bounded ? XMFLOAT3{unit(value.x * factor), unit(value.y * factor), unit(value.z * factor)}
                   : XMFLOAT3{nonnegative(value.x * factor), nonnegative(value.y * factor), nonnegative(value.z * factor)};
}

ufbx_vec3 subtract(ufbx_vec3 a, ufbx_vec3 b) { return {{{a.x - b.x, a.y - b.y, a.z - b.z}}}; }
ufbx_vec3 scale(ufbx_vec3 a, double b) { return {{{a.x * b, a.y * b, a.z * b}}}; }
double dot(ufbx_vec3 a, ufbx_vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
ufbx_vec3 cross(ufbx_vec3 a, ufbx_vec3 b) { return {{{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}}}; }
double length(ufbx_vec3 a) { return std::sqrt(dot(a, a)); }
ufbx_vec3 normalize(ufbx_vec3 a) {
    auto const magnitude = length(a);
    if (!(magnitude > 0) || !std::isfinite(magnitude)) {
        throw std::invalid_argument("FBX geometry contains a zero or invalid normal/tangent.");
    }
    return scale(a, 1 / magnitude);
}
ufbx_vec3 unpack(XMFLOAT3 a) { return {{{a.x, a.y, a.z}}}; }
XMFLOAT3 position(ufbx_vec3 value) { return {finite(value.x), finite(value.y), finite(-value.z)}; }

XMFLOAT4X4 transform(ufbx_matrix const& m) {
    // ufbx is normalized to right-handed Y-up meters. Transpose to DirectX row
    // vectors and reflect both sides of the affine transform, as for glTF.
    XMFLOAT4X4 result(finite(m.m00), finite(m.m10), finite(-m.m20), 0, finite(m.m01), finite(m.m11), finite(-m.m21), 0, finite(-m.m02),
                      finite(-m.m12), finite(m.m22), 0, finite(m.m03), finite(m.m13), finite(-m.m23), 1);
    return result;
}

bool texture_enabled(ufbx_material_map const& map) { return map.texture && map.texture_enabled && !map.feature_disabled; }

double value(ufbx_material_map const& map, double fallback) { return map.has_value ? map.value_real : fallback; }
ufbx_vec3 color_value(ufbx_material_map const& map, ufbx_vec3 fallback) {
    if (!map.has_value) {
        return fallback;
    }
    return map.value_components == 1 ? ufbx_vec3{{{map.value_real, map.value_real, map.value_real}}} : map.value_vec3;
}

std::string identity(ufbx_element const& element, std::unordered_map<std::string, std::size_t> const& counts) {
    auto const name = text(element.name);
    if (!name.empty() && counts.at(name) == 1 && std::ranges::none_of(name, [](unsigned char c) { return c < 32; })) {
        return "name:" + name;
    }
    if (element.dom_node && element.dom_node->values.count != 0 && element.dom_node->values.data[0].type == UFBX_DOM_VALUE_NUMBER) {
        return "id:" + std::to_string(element.dom_node->values.data[0].value_int);
    }
    return "index:" + std::to_string(element.typed_id);
}

template <class List> auto name_counts(List const& entries) {
    std::unordered_map<std::string, std::size_t> result;
    for (auto const* entry : entries) {
        ++result[text(entry->name)];
    }
    return result;
}

struct UvMapping {
    std::string           set;
    std::array<double, 6> matrix{{1, 0, 0, 0, 1, 0}};
    bool operator==(UvMapping const&) const = default;
};

UvMapping mapping(ufbx_texture const& texture) {
    UvMapping result{.set = text(texture.uv_set)};
    if (texture.has_uv_transform) {
        auto const& m = texture.uv_to_texture;
        if (m.m20 != 0 || m.m21 != 0 || m.m23 != 0) {
            throw std::invalid_argument("Three-dimensional FBX texture projection is unsupported; bake a UV texture first.");
        }
        result.matrix = {{m.m00, m.m01, m.m03, m.m10, m.m11, m.m13}};
        for (auto component : result.matrix) {
            static_cast<void>(finite(component));
        }
    }
    return result;
}

struct Material {
    std::string                                     name, key;
    std::shared_ptr<SurfaceMaterial const>          surface;
    std::vector<UvMapping>                          mappings;
    std::optional<ModelMetallicRoughnessExpression> metallic_roughness;
    std::vector<std::string>                        missing_bindings{};
};

struct Image {
    std::shared_ptr<ImageAsset const> source;
    platform::RgbaImage               pixels;
};

enum class Channel { Red, Green, Blue, Alpha, Luminance };

struct Texture {
    ufbx_texture const* file = nullptr;
    UvMapping           mapping;
    TextureAddress      u = TextureAddress::Repeat, v = TextureAddress::Repeat;
};

class Reader {
public:
    Reader(Path path, ModelSourceFile const& observer, ModelImportOptions options) : path_(std::move(path)), observer_(observer) {
        result_.format = ModelFormat::Fbx;
        result_.import_options = options;
    }

    ModelSource read(bool include_unused_images) {
        auto const     document = bytes(path_.filename());
        auto const     input = document.bytes();
        auto const     filename = path_text(path_);
        ufbx_load_opts options{};
        options.filename = {filename.data(), filename.size()};
        options.file_format = UFBX_FILE_FORMAT_FBX;
        options.target_axes = ufbx_axes_right_handed_y_up;
        options.target_camera_axes = ufbx_axes_right_handed_y_up;
        options.target_light_axes = ufbx_axes_right_handed_y_up;
        options.target_unit_meters = 1;
        options.handedness_conversion_axis = UFBX_MIRROR_AXIS_Z;
        options.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
        options.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_PRESERVE;
        options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
        options.pivot_handling = UFBX_PIVOT_HANDLING_RETAIN;
        options.generate_missing_normals = true;
        options.normalize_normals = true;
        options.evaluate_skinning = false;
        options.use_blender_pbr_material = true;
        options.index_error_handling = UFBX_INDEX_ERROR_HANDLING_ABORT_LOADING;
        options.unicode_error_handling = UFBX_UNICODE_ERROR_HANDLING_ABORT_LOADING;
        options.node_depth_limit = 1024;
        // ufbx owns the DOM and embedded content until the scene is released.
        // Keep small allocations on the heap and page large arrays through disk.
        ufbx_allocator_opts allocator{};
        allocator.allocator.alloc_fn = [](void*, std::size_t size) { return platform::allocate_import_scratch(size); };
        allocator.allocator.free_fn = [](void*, void* data, std::size_t size) { platform::free_import_scratch(data, size); };
        allocator.memory_limit = max_payload_bytes + std::min<std::size_t>(input.size(), 3ULL << 30);
        options.temp_allocator = allocator;
        options.result_allocator = allocator;
        options.retain_dom = true;
        options.path_separator = '/';
        // External resources are read through the same observed dependency path as
        // OBJ/glTF, so managed copies and source-change checks cover every byte.
        options.load_external_files = false;
        ufbx_error                                              error{};
        std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(ufbx_load_memory(input.data(), input.size(), &options, &error),
                                                                      &ufbx_free_scene);
        if (!scene) {
            std::array<char, 2048> message{};
            ufbx_format_error(message.data(), message.size(), &error);
            throw std::invalid_argument("Could not parse FBX: " + std::string(message.data()));
        }
        scene_ = scene.get();
        mesh_names_ = name_counts(scene_->meshes);
        material_names_ = name_counts(scene_->materials);
        prepare_mesh_identities();
        FbxAnimationImport animation(result_, *scene_, [&](std::string message) { diagnostic(std::move(message)); });
        animation_ = &animation;
        if (scene_->cache_deformers.count) {
            diagnostic("FBX external vertex caches are not evaluated; export a baked mesh for matching cache deformation.");
        }
        for (auto const& warning : scene_->metadata.warnings) {
            diagnostic("FBX parser: " + text(warning.description));
        }
        build_nodes();
        if (skipped_triangles_) {
            diagnostic("Skipped " + std::to_string(skipped_triangles_) + " degenerate FBX triangles at native float precision.");
        }
        if (repaired_normals_) {
            diagnostic("Replaced " + std::to_string(repaired_normals_) + " invalid FBX corner normals with face normals.");
        }
        if (repaired_tangents_) {
            diagnostic("Generated orthogonal fallback tangents for " + std::to_string(repaired_tangents_) + " FBX vertices.");
        }
        animation.finish();
        if (result_.mesh_sources.empty() && result_.cameras.empty() && result_.lights.empty()) {
            throw std::invalid_argument("The FBX contains no polygon meshes, cameras, or supported lights.");
        }
        if (include_unused_images) {
            for (auto const& file : scene_->texture_files) {
                if (file.content.size == 0) {
                    try {
                        auto const relative = resolve_texture_path(file.relative_filename, file.filename, file.absolute_filename);
                        if (!observed_.contains(relative)) {
                            static_cast<void>(bytes(relative));
                        }
                    } catch (MissingTextureDependency const& error) {
                        missing_texture(error);
                    }
                }
            }
        }
        return std::move(result_);
    }

private:
    void prepare_mesh_identities() {
        struct Variant {
            std::string                signature, representative;
            std::vector<std::uint32_t> nodes;
        };
        auto const                                                 node_names = name_counts(scene_->nodes);
        std::unordered_map<ufbx_mesh const*, std::vector<Variant>> variants;
        for (auto const* node : scene_->nodes) {
            if (!node->mesh) {
                continue;
            }
            std::string signature;
            for (auto const& part : node->mesh->material_parts) {
                if (part.num_triangles == 0) {
                    continue;
                }
                auto const* material = part.index < node->materials.count ? node->materials.data[part.index] : nullptr;
                auto const  key = material ? identity(material->element, material_names_) : "default";
                signature += std::to_string(key.size()) + ":" + key + ";";
            }
            auto const node_key = identity(node->element, node_names);
            auto&      entries = variants[node->mesh];
            auto       entry = std::ranges::find(entries, signature, &Variant::signature);
            if (entry == entries.end()) {
                entries.push_back({.signature = std::move(signature), .representative = node_key, .nodes = {node->typed_id}});
            } else {
                entry->representative = std::min(entry->representative, node_key);
                entry->nodes.push_back(node->typed_id);
            }
        }
        for (auto const& [geometry, entries] : variants) {
            auto const base = identity(geometry->element, mesh_names_);
            for (auto const& entry : entries) {
                // A source mesh keeps its identity when slots or faces are reordered.
                // If instances bind different materials, a stable source node names
                // each binding variant; identical instances still share one asset.
                auto const key = entries.size() == 1 ? base : base + ":instance:" + entry.representative;
                for (auto node : entry.nodes) {
                    mesh_keys_.emplace(node, key);
                }
            }
        }
    }

    void diagnostic(std::string message) {
        if (std::ranges::find(result_.diagnostics, message) == result_.diagnostics.end()) {
            result_.diagnostics.push_back(std::move(message));
        }
    }

    void missing_texture(MissingTextureDependency const& error) {
        if (!result_.import_options.allow_missing_textures) {
            throw error;
        }
        diagnostic(std::string(error.what()) +
                   ". Imported without this texture; repair its native material binding or relink a complete source.");
    }

    platform::MappedFile bytes(Path const& relative) {
        platform::MappedFile const data(path_.parent_path() / relative);
        if (observer_) {
            observer_(relative, data.bytes());
        }
        observed_.insert(relative);
        return data;
    }

    Path resolve_texture_path(ufbx_string relative, ufbx_string filename, ufbx_string absolute) {
        auto const decoded = [](ufbx_string value) {
            auto name = text(value);
            std::replace(name.begin(), name.end(), '\\', '/');
            if (name.find('\0') != std::string::npos) {
                throw std::invalid_argument("An FBX texture filename contains a NUL byte.");
            }
            return Path(std::u8string(name.begin(), name.end())).lexically_normal();
        };
        Path              basename;
        std::vector<Path> candidates;
        for (auto name : {relative, filename, absolute}) {
            auto const candidate = decoded(name);
            if (basename.empty() && !candidate.filename().empty()) {
                basename = candidate.filename();
            }
            if (!candidate.empty() && !candidate.has_root_path() && path_text(candidate).find(':') == std::string::npos) {
                if (std::filesystem::is_regular_file(path_.parent_path() / candidate)) {
                    return candidate;
                }
                candidates.push_back(candidate);
            }
        }
        // FBX exporters often retain an unavailable artist-machine absolute path.
        // Only deterministic nearby-file fallback is allowed, never arbitrary absolute reads.
        std::vector<Path> matches;
        for (auto const& candidate :
             {basename, Path(path_.stem().wstring() + L".fbm") / basename, Path("Textures") / basename, Path("textures") / basename}) {
            if (!basename.empty()) {
                candidates.push_back(candidate);
            }
            if (!basename.empty() && std::filesystem::is_regular_file(path_.parent_path() / candidate) &&
                std::ranges::none_of(matches, [&](auto const& found) {
                    return std::filesystem::equivalent(path_.parent_path() / found, path_.parent_path() / candidate);
                })) {
                matches.push_back(candidate);
            }
        }
        // The fallback is only unambiguous while no other candidate exists.
        for (auto const& candidate : candidates) {
            if (!std::filesystem::is_regular_file(path_.parent_path() / candidate) &&
                !std::ranges::contains(result_.missing_images, candidate)) {
                result_.missing_images.push_back(candidate);
            }
        }
        if (matches.empty()) {
            throw MissingTextureDependency("An FBX texture dependency is missing: " + path_text(basename));
        }
        if (matches.size() != 1) {
            throw std::invalid_argument("An FBX texture filename matches multiple nearby files: " + path_text(basename));
        }
        diagnostic("Resolved an FBX texture's unavailable stored path to nearby file " + path_text(matches[0]) + ".");
        return matches[0];
    }

    Image& decoded(Image& image) {
        if (image.pixels.pixels.empty()) {
            auto const extent = platform::texture_image_dimensions(image.source->bytes());
            auto const size = std::size_t(extent.width) * extent.height * 4;
            if (size > max_payload_bytes - decoded_image_bytes_) {
                throw std::invalid_argument("FBX material exceeds the 1 GiB decoded-image staging limit.");
            }
            image.pixels = platform::decode_texture_image(image.source->bytes());
            decoded_image_bytes_ += size;
            active_images_.push_back(&image);
        }
        return image;
    }
    void release_pixels() {
        for (auto* image : active_images_) {
            image->pixels = {};
        }
        active_images_.clear();
        decoded_image_bytes_ = 0;
    }
    std::vector<Image*> active_images_;

    Image& image(ufbx_texture const& texture) {
        auto                blob = texture.content;
        std::optional<Path> relative;
        std::string         key;
        if (texture.has_file && texture.file_index < scene_->texture_files.count) {
            auto const& file = scene_->texture_files.data[texture.file_index];
            blob = file.content;
            if (blob.size == 0) {
                relative = resolve_texture_path(file.relative_filename, file.filename, file.absolute_filename);
            }
        } else if (blob.size == 0) {
            relative = resolve_texture_path(texture.relative_filename, texture.filename, texture.absolute_filename);
        }
        key =
            relative ? "path:" + path_text(*relative) : "index:" + std::to_string(texture.has_file ? texture.file_index : texture.typed_id);
        if (auto found = images_.find(key); found != images_.end()) {
            return decoded(found->second);
        }
        platform::MappedFile          file;
        std::span<std::uint8_t const> encoded;
        if (relative) {
            file = bytes(*relative);
            encoded = file.bytes();
        } else {
            if (blob.size == 0 || blob.size > max_payload_bytes) {
                throw std::invalid_argument("Invalid embedded FBX image size.");
            }
            encoded = {static_cast<std::uint8_t const*>(blob.data), blob.size};
        }
        auto source = std::make_shared<ImageAsset const>(ImageAsset::imported(encoded));
        result_.images.push_back(
            {.image = source, .name = relative ? path_text(relative->stem()) : clean_name(texture.name, "Embedded texture"), .key = key});
        return decoded(images_.emplace(std::move(key), Image{std::move(source), {}}).first->second);
    }

    Texture texture(ufbx_texture const& source) {
        auto const* file = &source;
        if (source.type == UFBX_TEXTURE_SHADER && source.shader && source.shader->main_texture) {
            file = source.shader->main_texture;
        }
        if (file->type != UFBX_TEXTURE_FILE || (file->shader && file->shader->main_texture_output_index > 0)) {
            throw std::invalid_argument(
                "An FBX material uses an unsupported procedural/layered texture or shader output; bake it to a file texture.");
        }
        return {.file = file,
                .mapping = mapping(*file),
                .u = file->wrap_u == UFBX_WRAP_CLAMP ? TextureAddress::Clamp : TextureAddress::Repeat,
                .v = file->wrap_v == UFBX_WRAP_CLAMP ? TextureAddress::Clamp : TextureAddress::Repeat};
    }

    std::optional<Texture> texture(Material& material, ufbx_material_map const& map, std::string_view property) {
        if (!texture_enabled(map)) {
            return std::nullopt;
        }
        auto result = texture(*map.texture);
        try {
            static_cast<void>(image(*result.file));
        } catch (MissingTextureDependency const& error) {
            missing_texture(error);
            material.missing_bindings.emplace_back(property);
            diagnostic("FBX material " + material.name + " lacks an image for " + std::string(property) + ".");
            return std::nullopt;
        }
        return result;
    }

    TextureBinding bind(Material& material, Texture const& texture, std::shared_ptr<ImageAsset const> source, bool linear = false) {
        auto found = std::ranges::find(material.mappings, texture.mapping);
        if (found == material.mappings.end()) {
            if (material.mappings.size() == 2) {
                throw std::invalid_argument(
                    "An FBX material needs more than two distinct UV sets/transforms; bake its texture coordinates before import.");
            }
            material.mappings.push_back(texture.mapping);
            found = material.mappings.end() - 1;
        }
        return {.image = std::move(source),
                .texcoord = static_cast<unsigned>(found - material.mappings.begin()),
                .address_u = texture.u,
                .address_v = texture.v,
                .color_space = linear ? TextureColorSpace::Linear : TextureColorSpace::Automatic};
    }

    TextureBinding color_map(Material& material, std::string_view property, ufbx_material_map const& map) {
        auto source = texture(material, map, property);
        return source ? bind(material, *source, image(*source->file).source) : TextureBinding{};
    }

    std::shared_ptr<ImageAsset const> derived(Material const& material, std::string_view role, platform::RgbaImage const& pixels) {
        diagnostic("FBX material " + material.name + " derives a native image for " + std::string(role) + ".");
        if (pixels.pixels.size() > max_payload_bytes - decoded_image_bytes_) {
            throw std::invalid_argument("FBX source and derived textures exceed the 1 GiB decoded-image staging limit.");
        }
        auto image = std::make_shared<ImageAsset const>(ImageAsset::imported(platform::encode_texture_png(pixels)));
        result_.images.push_back(
            {.image = image, .name = material.name + " " + std::string(role), .key = "derived:" + material.key + ":" + std::string(role)});
        return image;
    }

    static std::uint8_t byte(double value) { return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255)); }

    static double sample(platform::RgbaImage const& image, unsigned x, unsigned y, unsigned width, unsigned height, Channel channel) {
        auto const sx =
            std::min(image.width - 1, static_cast<unsigned>((std::uint64_t(x) * 2 + 1) * image.width / (std::uint64_t(width) * 2)));
        auto const sy =
            std::min(image.height - 1, static_cast<unsigned>((std::uint64_t(y) * 2 + 1) * image.height / (std::uint64_t(height) * 2)));
        auto const offset = (std::size_t(sy) * image.width + sx) * 4;
        return channel == Channel::Luminance
                   ? (0.2126 * image.pixels[offset] + 0.7152 * image.pixels[offset + 1] + 0.0722 * image.pixels[offset + 2]) / 255
                   : image.pixels[offset + static_cast<unsigned>(channel)] / 255.0;
    }

    static bool has_alpha(platform::RgbaImage const& image) {
        for (std::size_t offset = 3; offset < image.pixels.size(); offset += 4) {
            if (image.pixels[offset] != 255) {
                return true;
            }
        }
        return false;
    }

    static void same_mapping(Texture const& a, Texture const& b) {
        if (a.mapping != b.mapping || a.u != b.u || a.v != b.v) {
            throw std::invalid_argument("FBX maps packed into one native texture must use the same UV set, transform, and addressing.");
        }
    }

    TextureBinding scalar_map(Material& material, std::string_view property, ufbx_material_map const& map, std::string_view role,
                              unsigned output_channel, Channel input_channel = Channel::Red, bool invert = false) {
        auto const source = texture(material, map, property);
        if (!source) {
            return {};
        }
        auto const&         input = image(*source->file).pixels;
        platform::RgbaImage pixels{input.width, input.height, std::vector<std::uint8_t>(input.pixels.size(), 255)};
        for (unsigned y = 0; y < pixels.height; ++y) {
            for (unsigned x = 0; x < pixels.width; ++x) {
                auto const v = sample(input, x, y, pixels.width, pixels.height, input_channel);
                pixels.pixels[(std::size_t(y) * pixels.width + x) * 4 + output_channel] = byte(invert ? 1 - v : v);
            }
        }
        return bind(material, *source, derived(material, role, pixels), true);
    }

    TextureBinding normal_map(Material& material, std::string_view property, ufbx_material_map const& map, std::string_view role) {
        auto const source = texture(material, map, property);
        if (!source) {
            return {};
        }
        auto const& input = image(*source->file);
        auto        pixels = input.pixels;
        bool const  two_channels =
            platform::is_dds_image(input.source->bytes()) && platform::dds_image_info(input.source->bytes()).channels == 2;
        // Normal maps use the original +V tangent direction; native UVs flip V.
        reflect_normal_map_v(pixels, two_channels);
        return bind(material, *source, derived(material, role, pixels), true);
    }

    void base_maps(Material& material, SurfaceMaterial& surface, ufbx_material_map const& base, ufbx_material_map const& opacity,
                   bool inverse_transparency) {
        auto const color_texture = texture(material, base, "base_color_texture");
        auto const opacity_texture = texture(material, opacity, "base_color_texture");
        if (std::ranges::contains(material.missing_bindings, "base_color_texture")) {
            return;
        }
        if (opacity_texture) {
            if (color_texture) {
                same_mapping(*color_texture, *opacity_texture);
            }
            auto const&         o = image(*opacity_texture->file).pixels;
            auto const*         c = color_texture ? &image(*color_texture->file).pixels : nullptr;
            auto const          opacity_is_alpha = has_alpha(o) && color_texture && color_texture->file == opacity_texture->file;
            platform::RgbaImage pixels{std::max(o.width, c ? c->width : 0U), std::max(o.height, c ? c->height : 0U), {}};
            pixels.pixels.resize(std::size_t(pixels.width) * pixels.height * 4);
            for (unsigned y = 0; y < pixels.height; ++y) {
                for (unsigned x = 0; x < pixels.width; ++x) {
                    auto const offset = (std::size_t(y) * pixels.width + x) * 4;
                    for (unsigned channel = 0; channel < 3; ++channel) {
                        pixels.pixels[offset + channel] =
                            c ? byte(sample(*c, x, y, pixels.width, pixels.height, static_cast<Channel>(channel))) : 255;
                    }
                    auto alpha = sample(o, x, y, pixels.width, pixels.height, opacity_is_alpha ? Channel::Alpha : Channel::Luminance);
                    if (inverse_transparency && !opacity_is_alpha) {
                        alpha = 1 - alpha;
                    }
                    if (c && !opacity_is_alpha) {
                        alpha *= sample(*c, x, y, pixels.width, pixels.height, Channel::Alpha);
                    }
                    pixels.pixels[offset + 3] = byte(alpha);
                }
            }
            surface.base_color_texture =
                bind(material, color_texture ? *color_texture : *opacity_texture, derived(material, "Base color + opacity", pixels));
            surface.alpha_blend = true;
        } else if (color_texture) {
            auto const& source = image(*color_texture->file);
            surface.base_color_texture = bind(material, *color_texture, source.source);
            surface.alpha_blend = surface.alpha_blend || has_alpha(source.pixels);
        }
    }

    void roughness_maps(Material& material, SurfaceMaterial& surface, ufbx_material_map const& roughness,
                        ufbx_material_map const& metalness, bool glossiness, bool gltf_channels) {
        auto const r = texture(material, roughness, "metallic_roughness_texture"),
                   m = texture(material, metalness, "metallic_roughness_texture");
        if (std::ranges::contains(material.missing_bindings, "metallic_roughness_texture")) {
            return;
        }
        if (!r && !m) {
            return;
        }
        using enum RoughnessChannel;
        auto const&                   primary = r ? *r : *m;
        auto                          binding = bind(material, primary, image(*primary.file).source, true);
        auto                          metallic = r && m ? image(*m->file).source : nullptr;
        std::optional<TextureMapping> mapping;
        if (metallic) {
            auto const other = texture_mapping(bind(material, *m, metallic, true));
            if (other != texture_mapping(binding))
                mapping = other;
            else if (metallic == binding.image)
                metallic.reset();
        }
        MetallicRoughnessChannels const channels{.roughness = r ? (gltf_channels ? Green : Red) : One,
                                                 .metallic = m ? (gltf_channels ? Blue : Red) : One,
                                                 // ufbx preserves the texture unchanged when the shader marks it
                                                 // as glossiness. Keep FBX's existing separate scalar conversion.
                                                 .invert_roughness = glossiness && r.has_value()};
        material.metallic_roughness = ModelMetallicRoughnessExpression{binding, metallic, channels, mapping};
        resolve_metallic_roughness(surface, *material.metallic_roughness);
        if (r && !roughness.has_value) {
            surface.roughness = 1;
        }
        if (m && !metalness.has_value) {
            surface.metallic = 1;
        }
    }

    Material& material(ufbx_material const* source) {
        if (auto found = materials_.find(source); found != materials_.end()) {
            return found->second;
        }
        Material result;
        result.name = source ? clean_name(source->name, "Material " + std::to_string(source->typed_id + 1)) : "Default material";
        result.key = source ? identity(source->element, material_names_) : "default";
        SurfaceMaterial surface;
        if (!source) {
            result.surface = std::make_shared<SurfaceMaterial const>(surface);
            return materials_.emplace(source, std::move(result)).first->second;
        }
        auto const& p = source->pbr;
        auto const& f = source->fbx;
        bool const  pbr = source->features.pbr.enabled || source->shader_type == UFBX_SHADER_BLENDER_PHONG;
        if (pbr) {
            surface.base_color =
                color(color_value(p.base_color, texture_enabled(p.base_color) ? ufbx_vec3{{{1, 1, 1}}} : ufbx_vec3{{{0.5, 0.5, 0.5}}}),
                      true, value(p.base_factor, 1));
            surface.roughness = unit(value(p.roughness, p.glossiness.has_value ? 1 - p.glossiness.value_real : 0.5));
            surface.metallic = unit(value(p.metalness, 0));
            surface.opacity = unit(value(p.opacity, 1));
            surface.specular_factor =
                source->features.specular.is_explicit && !source->features.specular.enabled ? 0 : unit(value(p.specular_factor, 1));
            surface.specular_color = color(color_value(p.specular_color, {{{1, 1, 1}}}));
            surface.index_of_refraction = finite(value(p.specular_ior, 1.5));
            if (surface.index_of_refraction != 0 && (surface.index_of_refraction < 1 || surface.index_of_refraction > 4)) {
                throw std::invalid_argument("FBX IOR must be zero or within the native [1, 4] range.");
            }
            surface.emission =
                color(color_value(p.emission_color, texture_enabled(p.emission_color) ? ufbx_vec3{{{1, 1, 1}}} : ufbx_vec3{}), false,
                      value(p.emission_factor, 1));
            surface.coat = source->features.coat.enabled ? unit(value(p.coat_factor, 0)) : 0;
            surface.coat_roughness = unit(value(p.coat_roughness, 0));
            surface.sheen_color = color(color_value(p.sheen_color, {}), true, value(p.sheen_factor, 1));
            surface.sheen_roughness = unit(value(p.sheen_roughness, 0));
            surface.transmission = source->features.transmission.enabled ? unit(value(p.transmission_factor, 0)) : 0;
            surface.attenuation_color = color(color_value(p.transmission_color, {{{1, 1, 1}}}));
            if (p.transmission_depth.has_value && p.transmission_depth.value_real > 0) {
                diagnostic(
                    "FBX transmission depth has no unambiguous thickness mapping; native attenuation distance/thickness remain unset.");
            }
            surface.alpha_blend = surface.opacity < 1;
            base_maps(result, surface, p.base_color, p.opacity, false);
            auto const glossiness = !texture_enabled(p.roughness) && texture_enabled(p.glossiness);
            roughness_maps(result, surface, glossiness ? p.glossiness : p.roughness, p.metalness, glossiness,
                           source->shader_type == UFBX_SHADER_GLTF_MATERIAL);
            surface.specular_texture = scalar_map(result, "specular_texture", p.specular_factor, "Specular factor", 3);
            surface.specular_color_texture = color_map(result, "specular_color_texture", p.specular_color);
            surface.emissive_texture = color_map(result, "emissive_texture", p.emission_color);
            surface.normal_texture = normal_map(result, "normal_texture", p.normal_map, "Normal");
            surface.normal_scale = p.normal_map.has_value && p.normal_map.value_components == 1 ? finite(p.normal_map.value_real) : 1;
            surface.occlusion_texture = scalar_map(result, "occlusion_texture", p.ambient_occlusion, "Occlusion", 0);
            surface.occlusion_strength =
                p.ambient_occlusion.has_value && p.ambient_occlusion.value_components == 1 ? unit(p.ambient_occlusion.value_real) : 1;
            surface.coat_texture = scalar_map(result, "coat_texture", p.coat_factor, "Coat", 0);
            surface.coat_roughness_texture = scalar_map(result, "coat_roughness_texture", p.coat_roughness, "Coat roughness", 1);
            surface.coat_normal_texture = normal_map(result, "coat_normal_texture", p.coat_normal, "Coat normal");
            surface.coat_normal_scale =
                p.coat_normal.has_value && p.coat_normal.value_components == 1 ? finite(p.coat_normal.value_real) : 1;
            surface.sheen_color_texture = color_map(result, "sheen_color_texture", p.sheen_color);
            surface.sheen_roughness_texture = scalar_map(result, "sheen_roughness_texture", p.sheen_roughness, "Sheen roughness", 3);
            surface.transmission_texture = scalar_map(result, "transmission_texture", p.transmission_factor, "Transmission", 0);
            for (auto const* unsupported :
                 {&p.base_factor, &p.emission_factor, &p.transmission_color, &p.sheen_factor, &p.coat_color, &p.transmission_depth,
                  &p.diffuse_roughness, &p.specular_anisotropy, &p.specular_rotation, &p.subsurface_factor, &p.subsurface_color,
                  &p.thin_film_thickness, &p.displacement_map, &p.tangent_map, &p.matte_color}) {
                if (texture_enabled(*unsupported)) {
                    diagnostic("FBX material " + result.name +
                               " uses additional texture-driven shading properties without native mappings; these maps are not applied.");
                }
            }
            if (value(p.specular_anisotropy, 0) != 0 || value(p.subsurface_factor, 0) != 0 || value(p.diffuse_roughness, 0) != 0 ||
                value(p.thin_film_factor, 0) != 0 || value(p.matte_factor, 0) != 0) {
                diagnostic("FBX material " + result.name +
                           " uses anisotropy, subsurface, diffuse roughness, thin film, or matte behavior that is not reproduced.");
            }
        } else {
            surface.base_color = color(
                color_value(f.diffuse_color, texture_enabled(f.diffuse_color) ? ufbx_vec3{{{1, 1, 1}}} : ufbx_vec3{{{0.5, 0.5, 0.5}}}),
                true, value(f.diffuse_factor, 1));
            surface.specular_factor = source->shader_type == UFBX_SHADER_FBX_LAMBERT ? 0 : unit(value(f.specular_factor, 1));
            surface.specular_color = color(color_value(f.specular_color, {{{1, 1, 1}}}));
            auto const exponent = nonnegative(value(f.specular_exponent, 30));
            surface.roughness = static_cast<float>(std::sqrt(2 / (double(exponent) + 2)));
            surface.emission =
                color(color_value(f.emission_color, texture_enabled(f.emission_color) ? ufbx_vec3{{{1, 1, 1}}} : ufbx_vec3{}), false,
                      value(f.emission_factor, 1));
            auto const transparency_color = color_value(f.transparency_color, {{{1, 1, 1}}});
            auto const transparency = unit(value(f.transparency_factor, 0)) *
                                      unit(0.2126 * transparency_color.x + 0.7152 * transparency_color.y + 0.0722 * transparency_color.z);
            surface.opacity = 1 - transparency;
            surface.alpha_blend = surface.opacity < 1;
            base_maps(result, surface, f.diffuse_color, f.transparency_color, true);
            surface.specular_color_texture = color_map(result, "specular_color_texture", f.specular_color);
            surface.specular_texture = scalar_map(result, "specular_texture", f.specular_factor, "Specular factor", 3);
            surface.emissive_texture = color_map(result, "emissive_texture", f.emission_color);
            surface.normal_texture = normal_map(result, "normal_texture", f.normal_map, "Normal");
            diagnostic(
                "Legacy FBX Lambert/Phong materials are approximated with native GGX shading; transparency remains separate from physical transmission.");
            if (texture_enabled(f.specular_exponent) || texture_enabled(f.reflection_color) || texture_enabled(f.ambient_color) ||
                texture_enabled(f.displacement) || texture_enabled(f.vector_displacement)) {
                diagnostic("Legacy FBX shininess/reflection/ambient/displacement maps are unsupported and are not applied.");
            }
        }
        if (texture_enabled(f.bump)) {
            if (surface.normal_texture.image) {
                diagnostic("FBX material " + result.name + " has both normal and bump maps; the normal map is used.");
            } else if (auto const source_texture = texture(result, f.bump, "normal_texture")) {
                auto const& input = image(*source_texture->file).pixels;
                auto        pixels = input;
                auto const  amount = finite(value(f.bump_factor, 1));
                auto const  address = [](int coordinate, unsigned extent, TextureAddress mode) {
                    return static_cast<unsigned>(mode == TextureAddress::Clamp
                                                     ? std::clamp(coordinate, 0, static_cast<int>(extent) - 1)
                                                     : (coordinate % static_cast<int>(extent) + static_cast<int>(extent)) %
                                                           static_cast<int>(extent));
                };
                for (unsigned y = 0; y < pixels.height; ++y) {
                    for (unsigned x = 0; x < pixels.width; ++x) {
                        auto const h = [&](int sx, int sy) {
                            return sample(input, address(sx, pixels.width, source_texture->u),
                                          address(sy, pixels.height, source_texture->v), pixels.width, pixels.height, Channel::Luminance);
                        };
                        auto const dx =
                            (h(static_cast<int>(x) + 1, static_cast<int>(y)) - h(static_cast<int>(x) - 1, static_cast<int>(y))) *
                            pixels.width * 0.5;
                        auto const dy =
                            (h(static_cast<int>(x), static_cast<int>(y) + 1) - h(static_cast<int>(x), static_cast<int>(y) - 1)) *
                            pixels.height * 0.5;
                        auto const n = normalize({{{-dx * amount, -dy * amount, 1}}});
                        auto const offset = (std::size_t(y) * pixels.width + x) * 4;
                        pixels.pixels[offset] = byte(n.x * 0.5 + 0.5);
                        pixels.pixels[offset + 1] = byte(n.y * 0.5 + 0.5);
                        pixels.pixels[offset + 2] = byte(n.z * 0.5 + 0.5);
                        pixels.pixels[offset + 3] = 255;
                    }
                }
                surface.normal_texture = bind(result, *source_texture, derived(result, "Bump normal", pixels), true);
                diagnostic("FBX height maps are converted to tangent normal maps using finite differences in texture space.");
            }
        }
        if (surface.normal_texture.image && surface.coat_normal_texture.image &&
            surface.normal_texture.texcoord != surface.coat_normal_texture.texcoord) {
            throw std::invalid_argument("FBX base and coat normal maps must use the same native tangent UV set.");
        }
        surface.unlit = source->features.unlit.enabled;
        if (source->features.double_sided.is_explicit) {
            surface.double_sided = source->features.double_sided.enabled;
        }
        release_pixels();
        result.surface = std::make_shared<SurfaceMaterial const>(std::move(surface));
        return materials_.emplace(source, std::move(result)).first->second;
    }

    ufbx_vertex_vec2 const* uv_set(ufbx_mesh const& mesh, UvMapping const& mapping) {
        if (mapping.set.empty() || mapping.set == "default") {
            return mesh.vertex_uv.exists ? &mesh.vertex_uv : nullptr;
        }
        for (auto const& set : mesh.uv_sets) {
            if (set.vertex_uv.exists && text(set.name) == mapping.set) {
                return &set.vertex_uv;
            }
        }
        if (mesh.uv_sets.count == 1 && mesh.vertex_uv.exists) {
            diagnostic("FBX UV set '" + mapping.set + "' is missing. Used the mesh's only UV set '" + text(mesh.uv_sets.data[0].name) +
                       "'.");
            return &mesh.vertex_uv;
        }
        return nullptr;
    }

    XMFLOAT2 uv(ufbx_vertex_vec2 const* attribute, UvMapping const& mapping, std::uint32_t index) const {
        if (!attribute) {
            return {};
        }
        auto const  v = ufbx_get_vertex_vec2(attribute, index);
        auto const& m = mapping.matrix;
        return {finite(v.x * m[0] + v.y * m[1] + m[2]), finite(1 - (v.x * m[3] + v.y * m[4] + m[5]))};
    }

    struct VertexKey {
        using Values = std::array<std::uint32_t, sizeof(MeshVertex) / sizeof(std::uint32_t)>;
        static_assert(sizeof(Values) == sizeof(MeshVertex));
        Values        values;
        bool          mirrored;
        std::uint32_t control_point = 0;
        bool operator==(VertexKey const&) const = default;
    };
    struct VertexHash {
        std::size_t operator()(VertexKey const& key) const {
            std::size_t hash = key.mirrored ? 1 : 0;
            for (auto value : key.values) {
                hash ^= std::size_t(value) + 0x9e3779b9U + (hash << 6U) + (hash >> 2U);
            }
            hash ^= std::size_t(key.control_point) + 0x9e3779b9U + (hash << 6U) + (hash >> 2U);
            return hash;
        }
    };

    std::shared_ptr<MeshAsset const> primitive(ufbx_node const& node, ufbx_mesh const& mesh, ufbx_mesh_part const& part, Material& material,
                                               std::string const& name, std::size_t slot, bool unique_name, CanonicalMesh& definition) {
        if (part.num_triangles > (max_indices) / 3 || mesh.max_face_triangles > max_face_vertices - 2) {
            throw std::invalid_argument("FBX geometry exceeds the importer index or polygon size limit.");
        }
        if (part.num_empty_faces || part.num_line_faces || part.num_point_faces) {
            throw std::invalid_argument("FBX meshes must contain polygon faces; empty, line, and point faces are unsupported.");
        }
        auto result = std::make_shared<MeshAsset>();
        result->source_mesh_name = name;
        result->source_primitive_index = slot;
        result->source_name_unique = unique_name;
        auto const  first_mapping = material.mappings.empty() ? UvMapping{} : material.mappings[0];
        auto const  second_mapping = material.mappings.size() > 1 ? material.mappings[1] : UvMapping{};
        auto const* first_uv = uv_set(mesh, first_mapping);
        auto const* second_uv = material.mappings.size() > 1 ? uv_set(mesh, second_mapping) : nullptr;
        if (!material.mappings.empty() && (!first_uv || (material.mappings.size() > 1 && !second_uv))) {
            // Keep the shared source material intact for meshes with the requested UV sets.
            auto variant = std::make_shared<SurfaceMaterial>(*material.surface);
            for (std::size_t index = 0; index < material_texture_count; ++index) {
                auto const  property = static_cast<MaterialProperty>(static_cast<unsigned>(MaterialProperty::BaseColorTexture) + index);
                auto const& binding = material_texture(*variant, property);
                auto const missing_uv = [&](TextureBinding const& map) { return map.image && !(map.texcoord == 0 ? first_uv : second_uv); };
                if (missing_uv(binding) ||
                    (property == MaterialProperty::MetallicRoughnessTexture && missing_uv(variant->metallic_texture))) {
                    material_detail::set_texture_binding(*variant, property, {});
                    material.missing_bindings.emplace_back(material_property_metadata(property).name);
                    if (property == MaterialProperty::MetallicRoughnessTexture) {
                        variant->metallic_texture = {};
                        material.metallic_roughness.reset();
                    }
                }
            }
            diagnostic("FBX mesh '" + name + "' lacks unambiguous UV coordinates. Omitted affected texture bindings for '" + material.name +
                       "'.");
            material.key += first_uv ? "/missing-uv1" : second_uv ? "/missing-uv0" : "/missing-uvs";
            material.surface = std::move(variant);
        }
        auto const& surface = *material.surface;
        result->tangent_texcoord = surface.normal_texture.image        ? surface.normal_texture.texcoord
                                   : surface.coat_normal_texture.image ? surface.coat_normal_texture.texcoord
                                                                       : 0;
        result->texcoord_mask = static_cast<std::uint8_t>((first_uv ? 1 : 0) | (second_uv ? 2 : 0));
        // Keep only indices in the lookup. The output already owns the full
        // vertex and control point. Mirrored UV islands use the high bit.
        constexpr std::uint32_t                             mirror_bit = 1U << 31;
        std::unordered_multimap<std::size_t, std::uint32_t> lookup;
        result->indices.reserve(part.num_triangles * 3);
        std::vector<std::uint32_t> indices(mesh.max_face_triangles * 3);
        std::vector<std::uint32_t> control_points;
        bool const                 deformed = mesh.skin_deformers.count || mesh.blend_deformers.count;
        auto&                      boundary = definition.boundaries;
        for (auto const face_index : part.face_indices) {
            if (mesh.face_hole.count > face_index && mesh.face_hole.data[face_index]) {
                throw std::invalid_argument("FBX polygon holes must be triangulated by the source authoring tool.");
            }
            auto const face = mesh.faces.data[face_index];
            auto const triangles = ufbx_triangulate_face(indices.data(), indices.size(), &mesh, face);
            if (triangles != face.num_indices - 2) {
                throw std::invalid_argument("Could not triangulate an FBX polygon completely.");
            }
            auto const face_id = static_cast<std::uint32_t>(boundary.faces.size());
            auto const first_corner = static_cast<std::uint32_t>(boundary.corner_points.size());
            for (std::size_t triangle = 0; triangle < triangles; ++triangle) {
                std::array<std::uint32_t, 3> corners{{indices[triangle * 3], indices[triangle * 3 + 2], indices[triangle * 3 + 1]}};
                std::array<MeshVertex, 3>    vertices{};
                for (std::size_t i = 0; i < 3; ++i) {
                    auto const index = corners[i];
                    auto const point = ufbx_get_vertex_vec3(&mesh.vertex_position, index);
                    vertices[i].position = position(point);
                    vertices[i].uv = uv(first_uv, first_mapping, index);
                    vertices[i].uv1 = uv(second_uv, second_mapping, index);
                    if (mesh.vertex_color.exists) {
                        auto const color = ufbx_get_vertex_vec4(&mesh.vertex_color, index);
                        vertices[i].color = {nonnegative(color.x), nonnegative(color.y), nonnegative(color.z), unit(color.w)};
                    }
                }
                auto const a = result->tangent_texcoord == 0 ? vertices[0].uv : vertices[0].uv1;
                auto const b = result->tangent_texcoord == 0 ? vertices[1].uv : vertices[1].uv1;
                auto const c = result->tangent_texcoord == 0 ? vertices[2].uv : vertices[2].uv1;
                auto const du1 = double(b.x) - a.x, dv1 = double(b.y) - a.y, du2 = double(c.x) - a.x, dv2 = double(c.y) - a.y;
                auto const determinant = du1 * dv2 - dv1 * du2;
                auto const e1 = subtract(unpack(vertices[1].position), unpack(vertices[0].position));
                auto const e2 = subtract(unpack(vertices[2].position), unpack(vertices[0].position));
                auto const face_normal = cross(e1, e2);
                if (!(length(face_normal) > 0)) {
                    ++skipped_triangles_;
                    continue;
                }
                if (boundary.faces.size() == face_id) {
                    if (face.num_indices > UINT32_MAX - boundary.corner_points.size()) {
                        throw std::length_error("Too many FBX polygon corners.");
                    }
                    boundary.faces.push_back(
                        {first_corner, face.num_indices, face_index, 0, static_cast<std::uint32_t>(definition.indexed.size())});
                    for (std::uint32_t j = 0; j < face.num_indices; ++j) {
                        boundary.corner_points.push_back(mesh.vertex_indices.data[face.index_begin + j]);
                    }
                }
                CanonicalTriangle mapping{.face = face_id};
                for (std::size_t j = 0; j < 3; ++j) {
                    mapping.corners[j] = first_corner + (corners[j] - face.index_begin);
                }
                boundary.triangles.push_back(mapping);
                for (std::size_t corner = 0; corner < vertices.size(); ++corner) {
                    auto const normal = ufbx_get_vertex_vec3(&mesh.vertex_normal, corners[corner]);
                    auto const magnitude = length(normal);
                    if (magnitude > 0 && std::isfinite(magnitude)) {
                        vertices[corner].normal = position(scale(normal, 1 / magnitude));
                    } else {
                        // The cross product already uses the reflected positions and native winding.
                        auto const n = normalize(face_normal);
                        vertices[corner].normal = {finite(n.x), finite(n.y), finite(n.z)};
                        ++repaired_normals_;
                    }
                    auto const&     vertex = vertices[corner];
                    auto const      point = mesh.vertex_indices.data[corners[corner]];
                    VertexKey const key{std::bit_cast<VertexKey::Values>(vertex), determinant < 0, deformed ? point : 0};
                    auto const      hash = VertexHash{}(key);
                    auto const [first, last] = lookup.equal_range(hash);
                    auto const found = std::find_if(first, last, [&](auto const& entry) {
                        auto const index = entry.second & ~mirror_bit;
                        return bool(entry.second & mirror_bit) == key.mirrored && (!deformed || control_points[index] == point) &&
                               std::bit_cast<VertexKey::Values>(result->vertices[index]) == key.values;
                    });
                    auto       index = static_cast<std::uint32_t>(result->vertices.size());
                    if (found == last) {
                        if (index >= max_vertices) {
                            throw std::invalid_argument("FBX vertex stream exceeds the import limit.");
                        }
                        lookup.emplace(hash, index | (key.mirrored ? mirror_bit : 0U));
                        result->vertices.push_back(vertex);
                        control_points.push_back(point);
                    } else {
                        index = found->second & ~mirror_bit;
                    }
                    result->indices.push_back(index);
                }
            }
        }
        if (result->vertices.empty()) {
            return {};
        }
        decltype(lookup){}.swap(lookup);
        result->min = result->max = result->vertices[0].position;
        for (std::size_t i = 0; i < result->vertices.size(); ++i) {
            auto&      vertex = result->vertices[i];
            auto const p = vertex.position;
            result->min = {std::min(result->min.x, p.x), std::min(result->min.y, p.y), std::min(result->min.z, p.z)};
            result->max = {std::max(result->max.x, p.x), std::max(result->max.y, p.y), std::max(result->max.z, p.z)};
        }
        animation_->deformers(*result, node, control_points);
        staging_.stage(*result);
        definition.indexed.push_back({.source = result,
                                      .has_normals = true,
                                      .has_colors = bool(mesh.vertex_color.exists),
                                      .frames = FrameGeneration::MikkWithFallback});
        result = std::make_shared<MeshAsset>(*result);
        generate_tangents(*result);
        repaired_tangents_ += repair_unassigned_tangents(*result);
        staging_.stage(*result);
        if (result->vertices.size() > max_vertices) {
            throw std::invalid_argument("FBX tangent splitting exceeds the vertex limit.");
        }
        return result;
    }

    std::optional<std::size_t> mesh(ufbx_node const& node) {
        auto const& geometry = *node.mesh;
        auto const  name = clean_name(geometry.name, clean_name(node.name, "Mesh " + std::to_string(geometry.typed_id + 1)));
        auto        key = mesh_keys_.at(node.typed_id);
        // FBX instances may bind different materials to the same geometry. Preserve
        // every binding, while sharing one native mesh for identical material variants.
        std::vector<Material*> materials;
        for (auto part_index : geometry.material_part_usage_order) {
            auto const& part = geometry.material_parts.data[part_index];
            if (part.num_triangles == 0) {
                continue;
            }
            auto const* source = part.index < node.materials.count ? node.materials.data[part.index] : nullptr;
            auto&       item = material(source);
            materials.push_back(&item);
        }
        if (auto found = meshes_.find(key); found != meshes_.end()) {
            return found->second;
        }
        if (geometry.subdivision_render_levels || geometry.subdivision_preview_levels) {
            diagnostic("FBX subdivision settings are not applied; the imported mesh contains the source control polygons.");
        }
        ModelMeshSource source{.name = name, .key = key, .primitives = {}};
        auto            definition = std::make_shared<CanonicalMesh>();
        if (geometry.num_vertices > UINT32_MAX) {
            throw std::length_error("Too many FBX control points.");
        }
        definition->boundaries.point_count = static_cast<std::uint32_t>(geometry.num_vertices);
        std::size_t slot = 0;
        for (auto part_index : geometry.material_part_usage_order) {
            auto const& part = geometry.material_parts.data[part_index];
            if (part.num_triangles == 0) {
                continue;
            }
            auto item = *materials[slot];
            auto shape = primitive(node, geometry, part, item, name, slot, key.starts_with("name:"), *definition);
            ++slot;
            if (!shape) {
                continue;
            }
            source.primitives.push_back(result_.meshes.size());
            result_.meshes.push_back(std::move(shape));
            result_.material_sources.push_back({.name = item.name,
                                                .key = item.key,
                                                .surface = item.surface,
                                                .metallic_roughness = std::move(item.metallic_roughness),
                                                .missing_bindings = std::move(item.missing_bindings)});
        }
        if (source.primitives.empty()) {
            meshes_.emplace(std::move(key), std::nullopt);
            return std::nullopt;
        }
        validate_canonical_mesh(*definition);
        source.canonical = std::move(definition);
        auto const index = result_.mesh_sources.size();
        result_.mesh_sources.push_back(std::move(source));
        meshes_.emplace(std::move(key), index);
        return index;
    }

    void build_nodes() {
        struct Pending {
            ufbx_node const*           node;
            std::optional<std::size_t> parent;
            bool                       visible;
        };
        std::vector<Pending> pending;
        for (std::size_t i = scene_->root_node->children.count; i != 0; --i) {
            pending.push_back({scene_->root_node->children.data[i - 1], {}, true});
        }
        while (!pending.empty()) {
            auto const current = pending.back();
            pending.pop_back();
            auto const& node = *current.node;
            auto const  name = clean_name(node.name, "Node " + std::to_string(node.typed_id + 1));
            auto const  local = current.parent ? node.node_to_parent : node.node_to_world;
            auto const  parent = result_.nodes.size();
            result_.nodes.push_back(
                {.name = name, .parent = current.parent, .mesh = {}, .transform = transform(local), .visible = node.visible});
            animation_->bind_node(result_.nodes.back(), node);
            bool const visible = current.visible && node.visible;
            if (node.camera) {
                auto const&       source = *node.camera;
                ModelCameraSource camera{.name = name, .key = "id:" + std::to_string(source.element_id)};
                camera.projection = source.projection_mode == UFBX_PROJECTION_MODE_ORTHOGRAPHIC
                                        ? ModelCameraSource::Projection::Orthographic
                                        : ModelCameraSource::Projection::Perspective;
                camera.near_distance_m = source.near_plane > 0 ? finite(source.near_plane) : .01F;
                if (source.far_plane > camera.near_distance_m)
                    camera.far_distance_m = finite(source.far_plane);
                else if (camera.projection == ModelCameraSource::Projection::Orthographic)
                    camera.far_distance_m = 1e6F;
                if (source.aspect_ratio > 0)
                    camera.aspect_ratio = finite(source.aspect_ratio);
                if (source.field_of_view_deg.y > 0)
                    camera.vertical_fov_radians = finite(source.field_of_view_deg.y) * .017453292519943295F;
                if (source.orthographic_size.x > 0 && source.orthographic_size.y > 0) {
                    camera.orthographic_magnification = {finite(source.orthographic_size.x) * .5F,
                                                         finite(source.orthographic_size.y) * .5F};
                }
                result_.nodes[parent].camera = result_.cameras.size();
                result_.cameras.push_back(std::move(camera));
            }
            if (node.light) {
                auto const& source = *node.light;
                if (source.type == UFBX_LIGHT_AREA || source.type == UFBX_LIGHT_VOLUME) {
                    diagnostic("FBX area/volume light '" + name +
                               "' retains its transform; convert it to an emissive mesh for native lighting.");
                } else {
                    ModelLightSource light{.name = name, .key = "id:" + std::to_string(source.element_id)};
                    light.kind = source.type == UFBX_LIGHT_DIRECTIONAL ? ModelLightSource::Kind::Directional
                                 : source.type == UFBX_LIGHT_SPOT      ? ModelLightSource::Kind::Spot
                                                                       : ModelLightSource::Kind::Point;
                    light.color = color(source.color, false);
                    light.intensity = nonnegative(source.intensity);
                    light.inner_cone_radians = finite(source.inner_angle) * .008726646259971648F;
                    light.outer_cone_radians = finite(source.outer_angle) * .008726646259971648F;
                    light.shadows = source.cast_shadows;
                    if (source.type == UFBX_LIGHT_SPOT && (!(light.outer_cone_radians > 0) || light.outer_cone_radians >= 1.57079632679F ||
                                                           light.inner_cone_radians > light.outer_cone_radians)) {
                        throw std::invalid_argument("FBX spotlight cone angles are invalid.");
                    }
                    auto const index = result_.lights.size();
                    result_.lights.push_back(std::move(light));
                    if (source.cast_light)
                        result_.nodes[parent].light = index;
                    else
                        result_.nodes.push_back({.name = name + " Light",
                                                 .parent = parent,
                                                 .mesh = {},
                                                 .transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
                                                 .light = index,
                                                 .visible = false});
                    diagnostic(
                        "FBX light intensity is authoring-tool dependent; values are imported on the native candela/lux scale and may need exposure adjustment.");
                    if (source.type != UFBX_LIGHT_DIRECTIONAL && source.decay != UFBX_LIGHT_DECAY_QUADRATIC) {
                        diagnostic("FBX non-physical light decay is converted to the native inverse-square falloff.");
                    }
                }
            }
            if (node.mesh && node.mesh->num_triangles) {
                auto mesh_node = parent;
                if (node.has_geometry_transform) {
                    result_.nodes.push_back(
                        {.name = name + " Geometry", .parent = parent, .mesh = {}, .transform = transform(node.geometry_to_node)});
                    mesh_node = result_.nodes.size() - 1;
                }
                animation_->bind_mesh(result_.nodes[mesh_node], node, node.has_geometry_transform);
                if (auto const asset = mesh(node)) {
                    result_.nodes[mesh_node].mesh = asset;
                    auto const  world = transform(node.geometry_to_world);
                    auto const& source = result_.mesh_sources[*asset];
                    for (auto primitive : source.primitives) {
                        if (!visible)
                            continue;
                        result_.instances.push_back(
                            {.name = source.primitives.size() == 1 ? name : name + " / " + result_.material_sources[primitive].name,
                             .mesh = primitive,
                             .transform = world});
                    }
                }
            } else if (node.attrib && node.attrib_type != UFBX_ELEMENT_EMPTY && node.attrib_type != UFBX_ELEMENT_BONE &&
                       node.attrib_type != UFBX_ELEMENT_LIGHT && node.attrib_type != UFBX_ELEMENT_CAMERA &&
                       node.attrib_type != UFBX_ELEMENT_MESH && node.attrib_type != UFBX_ELEMENT_LOD_GROUP) {
                throw std::invalid_argument(
                    "An FBX node contains unsupported non-polygon geometry or an attribute; tessellate it before import: " + name);
            }
            for (std::size_t i = node.children.count; i != 0; --i) {
                pending.push_back({node.children.data[i - 1], parent, visible});
            }
        }
    }

    Path                                                        path_;
    ModelSourceFile const&                                      observer_;
    GeometryStaging                                             staging_;
    ModelSource                                                 result_;
    ufbx_scene const*                                           scene_ = nullptr;
    FbxAnimationImport*                                         animation_ = nullptr;
    std::size_t                                                 decoded_image_bytes_ = 0;
    std::unordered_set<Path>                                    observed_;
    std::unordered_map<std::string, Image>                      images_;
    std::unordered_map<ufbx_material const*, Material>          materials_;
    std::unordered_map<std::string, std::size_t>                mesh_names_, material_names_;
    std::unordered_map<std::string, std::optional<std::size_t>> meshes_;
    std::size_t                                                 skipped_triangles_ = 0, repaired_normals_ = 0, repaired_tangents_ = 0;
    std::unordered_map<std::uint32_t, std::string>              mesh_keys_;
};
} // namespace

ModelSource load_fbx(std::filesystem::path const& path, ModelSourceFile const& observe, bool include_unused_images,
                     ModelImportOptions options) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset.Import.FBX", tajs::diagnostics::Category::Asset);
    return Reader(path, observe, options).read(include_unused_images);
}
} // namespace tajs::assets
