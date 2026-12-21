#include "engine/assets/obj.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/import_scratch.h"
#include "engine/platform/image.h"
#include "engine/platform/dds_image.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <numeric>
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

constexpr std::size_t   max_payload_bytes = 1ULL << 30;
constexpr std::size_t   max_vertices = max_payload_bytes / sizeof(MeshVertex);
constexpr std::size_t   max_face_vertices = 4096;
constexpr std::uint32_t missing_index = missing_mesh_attribute;
constexpr XMFLOAT4X4    identity(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);

std::string utf8(Path const& path) {
    auto const value = path.generic_u8string();
    return {reinterpret_cast<char const*>(value.data()), value.size()};
}

std::string_view trim(std::string_view value) {
    auto const first = value.find_first_not_of(" \t\r\n");
    return first == std::string_view::npos ? std::string_view{} : value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::vector<std::string_view> words(std::string_view text) {
    std::vector<std::string_view> result;
    while (!(text = trim(text)).empty()) {
        auto const end = text.find_first_of(" \t\r\n");
        result.push_back(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end);
    }
    return result;
}

double number(std::string_view token) {
    if (token.starts_with('+')) {
        token.remove_prefix(1);
    }
    double     value = 0;
    auto const parsed = std::from_chars(token.data(), token.data() + token.size(), value);
    if (token.empty() || parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || !std::isfinite(value) ||
        std::abs(value) > std::numeric_limits<float>::max()) {
        throw std::invalid_argument("Expected a finite, representable OBJ/MTL number.");
    }
    return value;
}

std::optional<double> optional_number(std::string_view token) {
    try {
        return number(token);
    } catch (std::invalid_argument const&) {
        return {};
    }
}

std::int64_t integer(std::string_view token) {
    if (token.starts_with('+')) {
        token.remove_prefix(1);
    }
    std::int64_t value = 0;
    auto const   parsed = std::from_chars(token.data(), token.data() + token.size(), value);
    if (token.empty() || parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size()) {
        throw std::invalid_argument("Expected an OBJ/MTL integer.");
    }
    return value;
}

float scalar(std::string_view text, bool unit = false) {
    auto const value = number(trim(text));
    if (unit && (value < 0 || value > 1)) {
        throw std::invalid_argument("An MTL factor must be between zero and one.");
    }
    return static_cast<float>(value);
}

XMFLOAT3 color(std::string_view text, bool unit) {
    auto const tokens = words(text);
    if (tokens.size() != 1 && tokens.size() != 3) {
        throw std::invalid_argument("MTL colors require one or three RGB values; spectral/XYZ colors are unsupported.");
    }
    auto const r = scalar(tokens[0], unit);
    auto const g = tokens.size() == 1 ? r : scalar(tokens[1], unit);
    auto const b = tokens.size() == 1 ? r : scalar(tokens[2], unit);
    if (r < 0 || g < 0 || b < 0) {
        throw std::invalid_argument("MTL color channels must be nonnegative.");
    }
    return {r, g, b};
}

std::vector<std::string> quoted_words(std::string_view text) {
    std::vector<std::string> result;
    while (!(text = trim(text)).empty()) {
        if (text.front() == '"' || text.front() == '\'') {
            auto const quote = text.front();
            auto const end = text.find(quote, 1);
            if (end == std::string_view::npos || (end + 1 < text.size() && text[end + 1] != ' ' && text[end + 1] != '\t')) {
                throw std::invalid_argument("An OBJ/MTL filename has an invalid quoted string.");
            }
            result.emplace_back(text.substr(1, end - 1));
            text.remove_prefix(end + 1);
        } else {
            auto const end = text.find_first_of(" \t");
            result.emplace_back(text.substr(0, end));
            text = end == std::string_view::npos ? std::string_view{} : text.substr(end);
        }
    }
    return result;
}

Path local_path(std::string name) {
    // Exporters commonly write Windows separators even in files copied to another OS.
    std::replace(name.begin(), name.end(), '\\', '/');
    Path result{std::u8string(name.begin(), name.end())};
    if (result.empty() || result.has_root_path() || name.find(':') != std::string::npos || name.find('\0') != std::string::npos) {
        throw std::invalid_argument("OBJ/MTL dependencies must use local relative paths.");
    }
    return result.lexically_normal();
}

template <class Fn> void lines(std::span<std::uint8_t const> bytes, Path const& file, Fn&& visit) {
    std::string_view text(reinterpret_cast<char const*>(bytes.data()), bytes.size());
    if (text.find('\0') != std::string_view::npos) {
        throw std::invalid_argument("An OBJ/MTL text file contains a NUL byte: " + utf8(file));
    }
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);
    }
    std::string continued;
    std::size_t line_number = 0;
    std::size_t first_line = 1;
    while (!text.empty()) {
        ++line_number;
        auto const newline = text.find('\n');
        auto       line = text.substr(0, newline);
        text = newline == std::string_view::npos ? std::string_view{} : text.substr(newline + 1);
        char quote = 0;
        for (std::size_t index = 0; index < line.size(); ++index) {
            auto const c = line[index];
            if (quote != 0 ? c == quote : c == '"' || c == '\'') {
                quote = quote != 0 ? 0 : c;
            } else if (c == '#' && quote == 0) {
                line = line.substr(0, index);
                break;
            }
        }
        line = trim(line);
        if (continued.empty()) {
            first_line = line_number;
        }
        if (line.ends_with('\\')) {
            continued.append(line.substr(0, line.size() - 1));
            continued.push_back(' ');
            continue;
        }
        if (!continued.empty()) {
            continued.append(line);
            line = continued;
        }
        if (!line.empty()) {
            auto const end = line.find_first_of(" \t");
            try {
                visit(line.substr(0, end), end == std::string_view::npos ? std::string_view{} : trim(line.substr(end)), first_line);
            } catch (std::exception const& error) {
                throw std::runtime_error(utf8(file) + ":" + std::to_string(first_line) + ": " + error.what());
            }
        }
        continued.clear();
    }
    if (!continued.empty()) {
        throw std::invalid_argument("An OBJ/MTL line continuation has no following line: " + utf8(file));
    }
}

struct Vec2 {
    double x = 0, y = 0;
};
struct Vec3 {
    double x = 0, y = 0, z = 0;
};
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, double b) { return {a.x * b, a.y * b, a.z * b}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 normalized(Vec3 a) {
    auto const magnitude = length(a);
    if (!(magnitude > 0) || !std::isfinite(magnitude)) {
        throw std::invalid_argument("An OBJ normal or face has zero or invalid area.");
    }
    return a * (1 / magnitude);
}
XMFLOAT3 packed(Vec3 value) { return {static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)}; }
Vec3 reflected(Vec3 value) { return {value.x, value.y, -value.z}; }
Vec3 unpacked(XMFLOAT3 value) { return {value.x, value.y, value.z}; }
double orient(Vec2 a, Vec2 b, Vec2 c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

struct Corner {
    std::uint32_t position = 0, uv = missing_index, normal = missing_index;
};
using FaceTriangle = std::array<std::uint32_t, 3>;
struct Face {
    std::vector<Corner>       corners;
    std::vector<FaceTriangle> triangles;
    Vec3                      normal;
};
struct BatchFace {
    std::size_t   first_corner, corner_count, first_triangle, triangle_count;
    std::uint32_t source_face, smoothing;
    Vec3          normal;
};
struct Batch {
    std::string                           name;
    platform::ScratchVector<Corner>       corners{};
    platform::ScratchVector<BatchFace>    faces{};
    platform::ScratchVector<FaceTriangle> triangles{};
};
struct Part {
    std::string        name;
    std::vector<Batch> batches;
};

std::uint32_t index(std::string_view token, std::size_t count) {
    auto value = integer(token);
    if (value == 0 || value < -static_cast<std::int64_t>(count) || value > static_cast<std::int64_t>(count)) {
        throw std::invalid_argument("An OBJ face index is zero or outside the attributes defined before it.");
    }
    return static_cast<std::uint32_t>(value > 0 ? value - 1 : static_cast<std::int64_t>(count) + value);
}

Corner corner(std::string_view token, std::size_t positions, std::size_t uvs, std::size_t normals) {
    Corner     result;
    auto const slash = token.find('/');
    result.position = index(token.substr(0, slash), positions);
    if (slash == std::string_view::npos) {
        return result;
    }
    token.remove_prefix(slash + 1);
    auto const second = token.find('/');
    if (!token.substr(0, second).empty()) {
        result.uv = index(token.substr(0, second), uvs);
    }
    if (second != std::string_view::npos) {
        if (token.find('/', second + 1) != std::string_view::npos || second + 1 == token.size()) {
            throw std::invalid_argument("An OBJ corner must be v, v/vt, v//vn, or v/vt/vn.");
        }
        result.normal = index(token.substr(second + 1), normals);
    } else if (result.uv == missing_index) {
        throw std::invalid_argument("An OBJ corner has an empty texture index.");
    }
    return result;
}

void triangulate(Face& face, std::span<Vec3 const> positions, std::size_t& projected_polygons) {
    auto const count = face.corners.size();
    Vec3       min = positions[face.corners.front().position], max = min;
    // Newell's normal keeps a planar n-gon's flat normal independent of triangulation.
    for (std::size_t i = 0; i < count; ++i) {
        auto const a = positions[face.corners[i].position];
        auto const b = positions[face.corners[(i + 1) % count].position];
        face.normal = face.normal + cross(a - positions[face.corners.front().position], b - positions[face.corners.front().position]);
        min = {std::min(min.x, a.x), std::min(min.y, a.y), std::min(min.z, a.z)};
        max = {std::max(max.x, a.x), std::max(max.y, a.y), std::max(max.z, a.z)};
    }
    auto const extent = length(max - min);
    auto const epsilon = std::max(extent * extent * 1e-12, std::numeric_limits<double>::min());
    if (length(face.normal) <= epsilon) {
        throw std::invalid_argument("An OBJ polygon has zero area or self-intersects.");
    }
    auto const        normal = normalized(face.normal);
    auto const        axis = std::abs(normal.x) > std::abs(normal.y) && std::abs(normal.x) > std::abs(normal.z) ? 0
                             : std::abs(normal.y) > std::abs(normal.z)                                          ? 1
                                                                                                                : 2;
    std::vector<Vec2> projected;
    projected.reserve(count);
    bool nonplanar = false;
    for (auto const& item : face.corners) {
        auto const p = positions[item.position] - positions[face.corners.front().position];
        if (std::abs(dot(p, normal)) > extent * 1e-5) {
            nonplanar = true;
        }
        projected.push_back(axis == 0 ? Vec2{p.y, p.z} : axis == 1 ? Vec2{p.z, p.x} : Vec2{p.x, p.y});
    }
    if (nonplanar) {
        // Rounded authoring coordinates can warp a polygon. Explicit corner
        // normals avoid inventing a flat face normal across the diagonal.
        if (std::ranges::any_of(face.corners, [](Corner const& c) { return c.normal == missing_index; })) {
            throw std::invalid_argument("A nonplanar OBJ polygon must be triangulated by its authoring tool.");
        }
        ++projected_polygons;
        if (count == 4) {
            // A warped quad can overlap itself only in projection. Choose
            // the diagonal with the smallest angle between its two triangles.
            auto const point = [&](unsigned i) { return positions[face.corners[i % 4].position]; };
            auto const triangle_normal = [&](unsigned i) { return cross(point(i + 1) - point(i), point(i + 2) - point(i)); };
            double     best = -2;
            for (unsigned i = 0; i < 2; ++i) {
                auto const a = triangle_normal(i), b = triangle_normal(i + 2);
                if (length(a) <= epsilon || length(b) <= epsilon) {
                    continue;
                }
                auto const alignment = dot(normalized(a), normalized(b));
                if (alignment > best) {
                    best = alignment;
                    face.triangles = {{i, i + 1, i + 2}, {i, i + 2, (i + 3) % 4}};
                }
            }
            if (!face.triangles.empty()) {
                return;
            }
        }
    }
    double signed_area = 0;
    for (std::size_t i = 0; i < count; ++i) {
        auto const a = projected[i], b = projected[(i + 1) % count];
        signed_area += a.x * b.y - a.y * b.x;
    }
    auto const winding = signed_area >= 0 ? 1.0 : -1.0;
    auto const between = [epsilon](Vec2 a, Vec2 b, Vec2 p) {
        return std::abs(orient(a, b, p)) <= epsilon && (p.x - a.x) * (p.x - b.x) + (p.y - a.y) * (p.y - b.y) <= epsilon;
    };
    for (std::size_t i = 0; i < count; ++i) {
        auto const a = projected[i], b = projected[(i + 1) % count];
        if ((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) <= epsilon) {
            throw std::invalid_argument("An OBJ polygon contains a duplicate consecutive corner.");
        }
        for (std::size_t j = i + 2; j < count; ++j) {
            if (i == 0 && j + 1 == count) {
                continue;
            }
            auto const c = projected[j], d = projected[(j + 1) % count];
            auto const ab_c = orient(a, b, c), ab_d = orient(a, b, d), cd_a = orient(c, d, a), cd_b = orient(c, d, b);
            if ((ab_c * ab_d < -epsilon * epsilon && cd_a * cd_b < -epsilon * epsilon) || between(a, b, c) || between(a, b, d) ||
                between(c, d, a) || between(c, d, b)) {
                throw std::invalid_argument("An OBJ polygon contains intersecting or overlapping edges.");
            }
        }
    }
    std::vector<std::uint32_t> ring(count);
    std::iota(ring.begin(), ring.end(), 0U);
    face.triangles.reserve(count - 2);
    while (ring.size() > 3) {
        bool removed = false;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            auto const a = ring[(i + ring.size() - 1) % ring.size()], b = ring[i], c = ring[(i + 1) % ring.size()];
            auto const area = orient(projected[a], projected[b], projected[c]) * winding;
            if (area <= epsilon) {
                continue;
            }
            bool occupied = false;
            for (auto const p : ring) {
                if (p != a && p != b && p != c && orient(projected[a], projected[b], projected[p]) * winding >= -epsilon &&
                    orient(projected[b], projected[c], projected[p]) * winding >= -epsilon &&
                    orient(projected[c], projected[a], projected[p]) * winding >= -epsilon) {
                    occupied = true;
                    break;
                }
            }
            if (!occupied) {
                face.triangles.push_back({a, b, c});
                ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(i));
                removed = true;
                break;
            }
        }
        if (!removed) {
            throw std::invalid_argument("Could not triangulate an OBJ polygon without degenerate triangles.");
        }
    }
    if (orient(projected[ring[0]], projected[ring[1]], projected[ring[2]]) * winding <= epsilon) {
        throw std::invalid_argument("An OBJ polygon ends in a degenerate triangle.");
    }
    face.triangles.push_back({ring[0], ring[1], ring[2]});
}

struct UvTransform {
    double scale_u = 1, scale_v = 1, offset_u = 0, offset_v = 0;
    bool operator==(UvTransform const&) const = default;
};
struct Map {
    Path           path;
    UvTransform    transform;
    TextureAddress address = TextureAddress::Repeat;
    char           channel = 'l';
    double         base = 0, gain = 1;
    float          bump_scale = 1;
};
struct Material {
    std::string                                     name;
    SurfaceMaterial                                 surface;
    std::unordered_map<std::string, Map>            maps;
    std::vector<UvTransform>                        transforms;
    bool                                            explicit_roughness = false, explicit_metallic = false;
    double                                          shininess = 1000;
    std::optional<ModelMetallicRoughnessExpression> metallic_roughness;
    std::vector<std::string>                        missing_bindings{};
};

Map texture_map(std::string_view text, Path const& directory, bool reflection = false) {
    auto const  tokens = quoted_words(text);
    Map         result;
    std::size_t i = 0;
    auto const  take = [&]() -> std::string_view {
        if (i >= tokens.size()) {
            throw std::invalid_argument("An MTL texture option is missing a value or filename.");
        }
        return tokens[i++];
    };
    while (i < tokens.size() && tokens[i].starts_with('-')) {
        auto const option = take();
        if (option == "-o" || option == "-s" || option == "-t") {
            std::array<double, 3> values = option == "-s" ? std::array<double, 3>{1, 1, 1} : std::array<double, 3>{0, 0, 0};
            unsigned              count = 0;
            while (count < 3 && i < tokens.size()) {
                auto const value = optional_number(tokens[i]);
                if (!value) {
                    break;
                }
                values[count++] = *value;
                ++i;
            }
            if (count == 0) {
                throw std::invalid_argument("MTL texture offsets/scales require at least one number.");
            }
            if (option == "-t") {
                if (values != std::array<double, 3>{0, 0, 0}) {
                    throw std::invalid_argument("MTL texture turbulence is unsupported.");
                }
            } else {
                if (values[2] != (option == "-s" ? 1 : 0)) {
                    throw std::invalid_argument("Three-dimensional MTL texture transforms are unsupported.");
                }
                if (option == "-s") {
                    result.transform.scale_u = values[0];
                    result.transform.scale_v = values[1];
                } else {
                    result.transform.offset_u = values[0];
                    result.transform.offset_v = values[1];
                }
            }
        } else if (option == "-clamp" || option == "-blendu" || option == "-blendv" || option == "-cc") {
            auto const value = take();
            if (value != "on" && value != "off") {
                throw std::invalid_argument("An MTL texture switch must be on or off.");
            }
            if (option == "-clamp") {
                result.address = value == "on" ? TextureAddress::Clamp : TextureAddress::Repeat;
            } else if ((option == "-cc" && value == "on") || (option != "-cc" && value == "off")) {
                throw std::invalid_argument("MTL color correction and per-axis disabled texture filtering are unsupported.");
            }
        } else if (option == "-bm") {
            result.bump_scale = scalar(take());
        } else if (option == "-mm") {
            result.base = number(take());
            result.gain = number(take());
        } else if (option == "-type" && reflection) {
            auto const value = take();
            if (value != "sphere" && value != "cube_top" && value != "cube_bottom" && value != "cube_front" && value != "cube_back" &&
                value != "cube_left" && value != "cube_right") {
                throw std::invalid_argument("Unknown MTL reflection map projection.");
            }
        } else if (option == "-imfchan") {
            auto const value = take();
            if (value.size() != 1 || std::string_view("rgbml").find(value[0]) == std::string_view::npos) {
                throw std::invalid_argument("MTL scalar textures support r, g, b, m (alpha), or l (luminance) channels.");
            }
            result.channel = value[0];
        } else {
            throw std::invalid_argument("Unsupported MTL texture option: " + std::string(option));
        }
    }
    if (i == tokens.size()) {
        throw std::invalid_argument("An MTL texture map requires a filename.");
    }
    std::string filename = tokens[i++];
    while (i < tokens.size()) {
        filename += " " + tokens[i++];
    }
    result.path = (directory / local_path(std::move(filename))).lexically_normal();
    return result;
}

struct Image {
    std::shared_ptr<ImageAsset const>  source;
    std::optional<platform::RgbaImage> pixels;
};

class Reader {
public:
    Reader(Path file, ModelSourceFile const& observer, ModelImportOptions options) : file_(std::move(file)), observer_(observer) {
        result_.format = ModelFormat::Obj;
        result_.import_options = options;
    }

    ModelSource read(bool include_unused_images) {
        auto const source = bytes(file_.filename());
        lines(source.bytes(), file_.filename(),
              [&](std::string_view command, std::string_view value, std::size_t) { obj_line(command, value); });
        if (projected_polygons_) {
            diagnostic("Triangulated " + std::to_string(projected_polygons_) +
                       " nonplanar OBJ polygons using their authored corner normals.");
        }
        if (collapsed_) {
            diagnostic("Skipped " + std::to_string(collapsed_) + " OBJ triangles that collapse at native float precision.");
        }
        if (partially_collapsed_) {
            diagnostic("Preserved the source boundaries of " + std::to_string(partially_collapsed_) +
                       " OBJ polygons whose rendered triangles partially collapse at native float precision.");
        }
        if (zero_area_ || collapsed_) {
            if (parts_.empty()) {
                throw std::invalid_argument("All OBJ faces have zero area.");
            }
            if (zero_area_) {
                diagnostic("Skipped " + std::to_string(zero_area_) + " zero-area OBJ faces.");
            }
        }
        if (parts_.empty()) {
            throw std::invalid_argument("The OBJ file contains no polygon faces.");
        }
        build_geometry();
        if (include_unused_images) {
            // A managed import owns unused sidecars too, without pretending their unsupported
            // shading roles or image formats became native textures.
            std::unordered_set<Path> included;
            for (auto const& material : materials_) {
                for (auto const& [_, map] : material.maps) {
                    if (!images_.contains(map.path) && included.insert(map.path).second && image_exists(map.path)) {
                        static_cast<void>(bytes(map.path));
                    }
                }
            }
        }
        return std::move(result_);
    }

private:
    platform::MappedFile bytes(Path const& relative) {
        platform::MappedFile const data(file_.parent_path() / relative);
        if (observer_) {
            observer_(relative, data.bytes());
        }
        return data;
    }

    void diagnostic(std::string message) {
        if (std::ranges::find(result_.diagnostics, message) == result_.diagnostics.end()) {
            result_.diagnostics.push_back(std::move(message));
        }
    }

    bool image_exists(Path const& relative) {
        if (missing_images_.contains(relative)) {
            return false;
        }
        if (images_.contains(relative) || std::filesystem::is_regular_file(file_.parent_path() / relative)) {
            return true;
        }
        auto const message = "OBJ image dependency is missing: " + utf8(relative);
        if (!result_.import_options.allow_missing_textures) {
            throw MissingTextureDependency(message);
        }
        missing_images_.insert(relative);
        result_.missing_images.push_back(relative);
        diagnostic(message + ". Imported without this texture; repair its native material binding or relink a complete source.");
        return false;
    }

    Image& decoded(Image& image) {
        if (!image.pixels) {
            auto const extent = platform::texture_image_dimensions(image.source->bytes());
            auto const size = std::size_t(extent.width) * extent.height * 4;
            if (size > max_payload_bytes - decoded_image_bytes_) {
                throw std::invalid_argument("OBJ material exceeds the 1 GiB decoded-image staging limit.");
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

    Image& image(Path const& path) {
        auto const found = images_.find(path);
        if (found != images_.end()) {
            return decoded(found->second);
        }
        auto source = std::make_shared<ImageAsset const>(ImageAsset::imported(bytes(path).bytes()));
        result_.images.push_back({.image = source, .name = utf8(path.stem()), .key = "path:" + utf8(path)});
        return decoded(images_.emplace(path, Image{std::move(source), {}}).first->second);
    }

    TextureBinding binding(Material& material, Map const& map, std::shared_ptr<ImageAsset const> source) {
        auto found = std::ranges::find(material.transforms, map.transform);
        if (found == material.transforms.end()) {
            if (material.transforms.size() == 2) {
                throw std::invalid_argument("An MTL material uses more than two distinct texture transforms; bake its UVs before import.");
            }
            material.transforms.push_back(map.transform);
            found = material.transforms.end() - 1;
        }
        return {.image = std::move(source),
                .texcoord = static_cast<unsigned>(found - material.transforms.begin()),
                .address_u = map.address,
                .address_v = map.address};
    }

    std::shared_ptr<ImageAsset const> derived(Material const& material, std::string_view role, platform::RgbaImage const& pixels) {
        diagnostic("OBJ material " + material.name + " derives a native image for " + std::string(role) + ".");
        if (pixels.pixels.size() > max_payload_bytes - decoded_image_bytes_) {
            throw std::invalid_argument("OBJ source and derived textures exceed the 1 GiB decoded-image staging limit.");
        }
        auto source = std::make_shared<ImageAsset const>(ImageAsset::imported(platform::encode_texture_png(pixels)));
        result_.images.push_back({.image = source,
                                  .name = material.name + " " + std::string(role),
                                  .key = "derived:" + material.name + ":" + std::string(role)});
        return source;
    }

    void obj_line(std::string_view command, std::string_view value) {
        if (command == "v" || command == "vn" || command == "vt") {
            auto const tokens = words(value);
            if (command == "vt") {
                if (tokens.empty() || tokens.size() > 3 || (tokens.size() == 3 && number(tokens[2]) != 0)) {
                    throw std::invalid_argument(
                        "OBJ texture coordinates require one or two values; nonzero 3D coordinates are unsupported.");
                }
                if (uvs_.size() >= max_vertices) {
                    throw std::invalid_argument("Too many OBJ texture coordinates.");
                }
                uvs_.push_back({number(tokens[0]), tokens.size() >= 2 ? number(tokens[1]) : 0});
            } else {
                if (tokens.size() != 3 && !(command == "v" && tokens.size() == 4)) {
                    throw std::invalid_argument("OBJ vertices/normals require xyz; vertex colors are unsupported.");
                }
                Vec3 vertex{number(tokens[0]), number(tokens[1]), number(tokens[2])};
                if (tokens.size() == 4 && number(tokens[3]) != 1) {
                    throw std::invalid_argument("Non-unit rational OBJ vertex weights require tessellation by the source authoring tool.");
                }
                auto& target = command == "v" ? positions_ : normals_;
                if (target.size() >= max_vertices) {
                    throw std::invalid_argument("Too many OBJ vertex attributes.");
                }
                target.push_back(command == "vn" ? normalized(vertex) : vertex);
            }
        } else if (command == "f") {
            if (face_count_ == missing_index) {
                throw std::length_error("Too many OBJ source faces.");
            }
            auto const source_face = face_count_++;
            auto const tokens = words(value);
            if (tokens.size() < 3 || tokens.size() > max_face_vertices) {
                throw std::invalid_argument("An OBJ polygon requires 3–4096 corners and the model must fit the importer geometry limit.");
            }
            Face face{};
            face.corners.reserve(tokens.size());
            for (auto const token : tokens) {
                face.corners.push_back(corner(token, positions_.size(), uvs_.size(), normals_.size()));
            }
            if (face.corners.size() == 3) {
                auto const a = positions_[face.corners[0].position];
                auto const b = positions_[face.corners[1].position];
                auto const c = positions_[face.corners[2].position];
                face.normal = cross(b - a, c - a);
                if (length(face.normal) == 0) {
                    ++zero_area_;
                    return;
                }
                face.triangles.push_back({0, 1, 2});
            } else {
                // A collapsed polygon may still have distinct UVs or indices.
                // Keep self-intersecting polygons with actual area errors fatal.
                auto const origin = positions_[face.corners.front().position];
                Vec3       edge{};
                bool       collinear = true;
                for (auto const& item : face.corners) {
                    auto const offset = positions_[item.position] - origin;
                    if (length(edge) == 0) {
                        edge = offset;
                    } else if (length(cross(edge, offset)) > 0) {
                        collinear = false;
                        break;
                    }
                }
                if (collinear) {
                    ++zero_area_;
                    return;
                }
                triangulate(face, positions_, projected_polygons_);
            }
            // Detect collapse in the actual native representation before
            // creating part/material slots or contributing smooth normals.
            auto const native = [&](std::uint32_t corner_index) {
                return unpacked(packed(positions_[face.corners[corner_index].position]));
            };
            auto const discarded = std::erase_if(face.triangles, [&](auto const& triangle) {
                auto const a = native(triangle[0]);
                return length(cross(native(triangle[1]) - a, native(triangle[2]) - a)) == 0;
            });
            collapsed_ += discarded;
            if (face.triangles.empty()) {
                return;
            }
            partially_collapsed_ += discarded != 0;
            if (!active_part_) {
                std::string name = object_name_;
                if (!group_name_.empty() && group_name_ != name) {
                    name += (name.empty() ? "" : " / ") + group_name_;
                }
                parts_.push_back({.name = name.empty() ? utf8(file_.stem()) : std::move(name), .batches = {}});
                active_part_ = parts_.size() - 1;
            }
            // Accumulate smooth normals once per polygon corner, across material boundaries.
            if (smoothing_) {
                for (auto const& item : face.corners) {
                    if (item.normal == missing_index) {
                        auto& normal = smooth_[{item.position, smoothing_}];
                        normal = normal + face.normal;
                    }
                }
            }
            auto& batches = parts_[*active_part_].batches;
            auto  batch = std::ranges::find(batches, material_name_, &Batch::name);
            if (batch == batches.end()) {
                batches.push_back({.name = material_name_});
                batch = std::prev(batches.end());
            }
            if (face.triangles.size() + batch->triangles.size() > max_payload_bytes / sizeof(std::uint32_t) / 3) {
                throw std::length_error("OBJ primitive exceeds the native index limit.");
            }
            batch->faces.push_back({.first_corner = batch->corners.size(),
                                    .corner_count = face.corners.size(),
                                    .first_triangle = batch->triangles.size(),
                                    .triangle_count = face.triangles.size(),
                                    .source_face = source_face,
                                    .smoothing = smoothing_,
                                    .normal = face.normal});
            batch->corners.insert(batch->corners.end(), face.corners.begin(), face.corners.end());
            batch->triangles.insert(batch->triangles.end(), face.triangles.begin(), face.triangles.end());
        } else if (command == "o" || command == "g") {
            (command == "o" ? object_name_ : group_name_) = value;
            if (command == "o") {
                group_name_.clear();
            }
            active_part_.reset();
        } else if (command == "usemtl") {
            material_name_ = value;
        } else if (command == "s") {
            auto const group = value == "off" ? 0 : value == "on" ? 1 : integer(value);
            if (group < 0 || static_cast<std::uint64_t>(group) > std::numeric_limits<std::uint32_t>::max()) {
                throw std::invalid_argument("An OBJ smoothing group must be a nonnegative 32-bit integer.");
            }
            smoothing_ = static_cast<std::uint32_t>(group);
        } else if (command == "mtllib") {
            auto const names = quoted_words(value);
            if (names.empty()) {
                throw std::invalid_argument("An OBJ mtllib declaration requires a filename.");
            }
            // Unquoted filenames containing spaces are common. Prefer the exact existing filename.
            auto const whole = local_path(std::string(value));
            if (names.size() > 1 && std::filesystem::is_regular_file(file_.parent_path() / whole)) {
                read_mtl(whole);
            } else {
                for (auto const& name : names) {
                    read_mtl(local_path(name));
                }
            }
        } else if (command == "l" || command == "p" || command == "curv" || command == "curv2" || command == "surf" || command == "call") {
            throw std::invalid_argument(
                "OBJ lines, points, free-form surfaces, and external geometry calls are unsupported; tessellate to polygon faces.");
        } else if (command == "vp" || command == "cstype" || command == "deg" || command == "bmat" || command == "step" ||
                   command == "parm" || command == "trim" || command == "hole" || command == "scrv" || command == "sp" ||
                   command == "end") {
            throw std::invalid_argument("Free-form OBJ geometry must be tessellated to polygons before import.");
        } else if (command == "mg" || command == "bevel" || command == "c_interp" || command == "d_interp" || command == "lod" ||
                   command == "usemap" || command == "maplib" || command == "shadow_obj" || command == "trace_obj" || command == "ctech" ||
                   command == "stech") {
            diagnostic("Ignored unsupported OBJ rendering hint: " + std::string(command) + ".");
        } else {
            throw std::invalid_argument("Unsupported OBJ statement: " + std::string(command));
        }
    }

    void read_mtl(Path const& path) {
        if (!libraries_.insert(path).second) {
            return;
        }
        auto const                 source = bytes(path);
        std::optional<std::size_t> current;
        lines(source.bytes(), path, [&](std::string_view command, std::string_view value, std::size_t) {
            if (command == "newmtl") {
                if (value.empty() || material_indices_.contains(std::string(value))) {
                    throw std::invalid_argument("MTL material names must be nonempty and unique across the source group.");
                }
                current = materials_.size();
                material_indices_.emplace(value, *current);
                Material material;
                material.name = value;
                materials_.push_back(std::move(material));
                return;
            }
            if (!current) {
                throw std::invalid_argument("MTL properties must follow a newmtl declaration.");
            }
            auto& material = materials_[*current];
            auto& surface = material.surface;
            if (command == "Kd") {
                surface.base_color = color(value, true);
            } else if (command == "Ks") {
                surface.specular_color = color(value, true);
                diagnostic("MTL Phong specular colors and Ns exponents are approximated by the native GGX material.");
            } else if (command == "Ke") {
                surface.emission = color(value, false);
            } else if (command == "Ns") {
                material.shininess = number(value);
                if (material.shininess < 0) {
                    throw std::invalid_argument("MTL shininess must be nonnegative.");
                }
                if (!material.explicit_roughness) {
                    surface.roughness = static_cast<float>(std::sqrt(2 / (material.shininess + 2)));
                }
                diagnostic("MTL Phong specular colors and Ns exponents are approximated by the native GGX material.");
            } else if (command == "Ni") {
                surface.index_of_refraction = scalar(value);
                if (surface.index_of_refraction < 1 || surface.index_of_refraction > 4) {
                    throw std::invalid_argument("MTL index of refraction must fit the native material range [1, 4].");
                }
            } else if (command == "d" || command == "Tr") {
                surface.opacity = command == "d" ? scalar(value, true) : 1 - scalar(value, true);
                surface.alpha_blend = surface.opacity < 1;
            } else if (command == "Pr") {
                surface.roughness = scalar(value, true);
                material.explicit_roughness = true;
            } else if (command == "Pm") {
                surface.metallic = scalar(value, true);
                material.explicit_metallic = true;
            } else if (command == "Ps") {
                surface.sheen_color = color(value, true);
            } else if (command == "Pc") {
                surface.coat = scalar(value, true);
            } else if (command == "Pcr") {
                surface.coat_roughness = scalar(value, true);
            } else if (command == "illum") {
                auto const model = integer(value);
                if (model < 0 || model > 10) {
                    throw std::invalid_argument("MTL illumination models must be in [0, 10].");
                }
                surface.unlit = model == 0;
                if (model == 1) {
                    surface.specular_factor = 0;
                } else if (model != 0) {
                    surface.specular_factor = 1;
                }
                if (model > 2) {
                    diagnostic(
                        "MTL illum " + std::to_string(model) +
                        " is unsupported; native PBR approximates its colors, opacity, and shininess. Legacy reflection/refraction is not reproduced.");
                }
            } else if (command == "Ka" || command == "Tf") {
                static_cast<void>(color(value, false));
                diagnostic("MTL ambient Ka and transmission-filter Tf have no direct native PBR mapping and are ignored.");
            } else if (command == "map_Kd" || command == "map_Ks" || command == "map_Ke" || command == "map_d" || command == "map_Ns" ||
                       command == "map_Pr" || command == "map_Pm" || command == "norm" || command == "bump" || command == "map_Bump" ||
                       command == "map_bump") {
                auto const key = command == "map_Bump" || command == "map_bump" ? "bump" : std::string(command);
                material.maps.insert_or_assign(key, texture_map(value, path.parent_path()));
            } else if (command.starts_with("map_") || command == "disp" || command == "decal" || command == "refl") {
                diagnostic("Unsupported MTL map is not applied: " + std::string(command) + ".");
                // Parse dependencies for managed-source closure, even when no native shading slot exists.
                auto const definition = texture_map(value, path.parent_path(), command == "refl");
                // Cube reflections can contain several declarations. Retain every sidecar.
                material.maps.insert_or_assign("unused:" + std::string(command) + ":" + utf8(definition.path), definition);
            } else if (command == "sharpness" || command == "aniso" || command == "anisor") {
                static_cast<void>(number(value));
                diagnostic("Unsupported MTL shading property is not applied: " + std::string(command) + ".");
            } else {
                throw std::invalid_argument("Unsupported MTL statement: " + std::string(command));
            }
        });
    }

    Map const* map(Material& material, std::string_view role, std::string_view property) {
        auto const found = material.maps.find(std::string(role));
        if (found == material.maps.end()) {
            return nullptr;
        }
        if (!image_exists(found->second.path)) {
            material.missing_bindings.emplace_back(property);
            diagnostic("MTL material " + material.name + " lacks " + std::string(role) + " for " + std::string(property) + ".");
            return nullptr;
        }
        return &found->second;
    }

    static double sample(platform::RgbaImage const& pixels, unsigned x, unsigned y, unsigned width, unsigned height, unsigned channel) {
        // Derived channel packing retains the source texels; the native sampler performs filtering.
        auto const sx =
            std::min(pixels.width - 1, static_cast<unsigned>((std::uint64_t(x) * 2 + 1) * pixels.width / (std::uint64_t(width) * 2)));
        auto const sy =
            std::min(pixels.height - 1, static_cast<unsigned>((std::uint64_t(y) * 2 + 1) * pixels.height / (std::uint64_t(height) * 2)));
        return pixels.pixels[(std::size_t(sy) * pixels.width + sx) * 4 + channel] / 255.0;
    }

    static double sample_scalar(platform::RgbaImage const& pixels, Map const& definition, unsigned x, unsigned y, unsigned width,
                                unsigned height) {
        auto const value = definition.channel == 'l'
                               ? 0.2126 * sample(pixels, x, y, width, height, 0) + 0.7152 * sample(pixels, x, y, width, height, 1) +
                                     0.0722 * sample(pixels, x, y, width, height, 2)
                               : sample(pixels, x, y, width, height,
                                        definition.channel == 'r'   ? 0
                                        : definition.channel == 'g' ? 1
                                        : definition.channel == 'b' ? 2
                                                                    : 3);
        return std::clamp(definition.base + definition.gain * value, 0.0, 1.0);
    }

    static std::uint8_t byte(double value) { return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255)); }

    static void matching_maps(Map const& a, Map const& b) {
        if (a.transform != b.transform || a.address != b.address) {
            throw std::invalid_argument("MTL maps packed into one native texture must share UV transforms and wrap/clamp modes.");
        }
    }

    static std::optional<RoughnessChannel> direct_channel(Map const* map) {
        using enum RoughnessChannel;
        if (!map)
            return One;
        if (map->base != 0 || map->gain != 1)
            return std::nullopt;
        switch (map->channel) {
            case 'r':
                return Red;
            case 'g':
                return Green;
            case 'b':
                return Blue;
            case 'm':
                return Alpha;
            default:
                return std::nullopt;
        }
    }

    TextureBinding metallic_roughness_map(Material& material, Map const* roughness, Map const* metalness, bool shininess) {
        if (roughness && metalness)
            matching_maps(*roughness, *metalness);
        auto const& primary = roughness ? *roughness : *metalness;
        auto const* r = roughness ? &image(roughness->path) : nullptr;
        auto const* m = metalness ? &image(metalness->path) : nullptr;
        auto const  roughness_channel = direct_channel(roughness);
        auto const  metallic_channel = direct_channel(metalness);
        auto const  same_extent = !r || !m || (r->pixels->width == m->pixels->width && r->pixels->height == m->pixels->height);
        if (roughness_channel && metallic_channel && !shininess && same_extent) {
            auto result = binding(material, primary, (r ? r : m)->source);
            result.color_space = TextureColorSpace::Linear;
            auto const                      secondary = r && m && r->source != m->source ? m->source : nullptr;
            MetallicRoughnessChannels const channels{.roughness = *roughness_channel, .metallic = *metallic_channel};
            material.metallic_roughness = ModelMetallicRoughnessExpression{result, secondary, channels};
            result.image = metallic_roughness_image(result.image, secondary, channels);
            return result;
        }
        if (!same_extent)
            diagnostic("MTL metallic and roughness maps for '" + material.name +
                       "' use different dimensions and were resampled to pack them.");
        auto const*         rp = r ? &*r->pixels : nullptr;
        auto const*         mp = m ? &*m->pixels : nullptr;
        platform::RgbaImage packed{
            std::max(rp ? rp->width : 0U, mp ? mp->width : 0U), std::max(rp ? rp->height : 0U, mp ? mp->height : 0U), {}};
        packed.pixels.resize(std::size_t(packed.width) * packed.height * 4, 255);
        for (unsigned y = 0; y < packed.height; ++y) {
            for (unsigned x = 0; x < packed.width; ++x) {
                auto const offset = (std::size_t(y) * packed.width + x) * 4;
                auto       value = roughness ? sample_scalar(*rp, *roughness, x, y, packed.width, packed.height) : 1;
                if (shininess)
                    value = std::sqrt(2 / (material.shininess * value + 2));
                packed.pixels[offset + 1U] = byte(value);
                packed.pixels[offset + 2U] = metalness ? byte(sample_scalar(*mp, *metalness, x, y, packed.width, packed.height)) : 255;
            }
        }
        auto result = binding(material, primary, derived(material, "Metallic roughness", packed));
        result.color_space = TextureColorSpace::Linear;
        return result;
    }

    TextureBinding color_binding(Material& material, Map const& definition) {
        if (definition.base != 0 || definition.gain != 1 || definition.channel != 'l') {
            throw std::invalid_argument(
                "MTL color maps do not support scalar -mm or -imfchan adjustments; bake these into the source image.");
        }
        return binding(material, definition, image(definition.path).source);
    }

    void prepare_material(Material& material) {
        auto&       surface = material.surface;
        auto const* diffuse = map(material, "map_Kd", "base_color_texture");
        auto const* opacity = map(material, "map_d", "base_color_texture");
        if (opacity && !std::ranges::contains(material.missing_bindings, "base_color_texture")) {
            if (diffuse) {
                matching_maps(*diffuse, *opacity);
                if (diffuse->base != 0 || diffuse->gain != 1 || diffuse->channel != 'l') {
                    throw std::invalid_argument("MTL diffuse maps do not support scalar channel adjustments.");
                }
            }
            auto const&         opacity_pixels = *image(opacity->path).pixels;
            auto const*         color_pixels = diffuse ? &*image(diffuse->path).pixels : nullptr;
            platform::RgbaImage packed_image{std::max(opacity_pixels.width, color_pixels ? color_pixels->width : 0U),
                                             std::max(opacity_pixels.height, color_pixels ? color_pixels->height : 0U),
                                             {}};
            packed_image.pixels.resize(std::size_t(packed_image.width) * packed_image.height * 4);
            for (unsigned y = 0; y < packed_image.height; ++y) {
                for (unsigned x = 0; x < packed_image.width; ++x) {
                    auto const offset = (std::size_t(y) * packed_image.width + x) * 4;
                    for (unsigned channel = 0; channel < 3; ++channel) {
                        packed_image.pixels[offset + channel] =
                            color_pixels ? byte(sample(*color_pixels, x, y, packed_image.width, packed_image.height, channel)) : 255;
                    }
                    auto const alpha = color_pixels ? sample(*color_pixels, x, y, packed_image.width, packed_image.height, 3) : 1;
                    packed_image.pixels[offset + 3] =
                        byte(alpha * sample_scalar(opacity_pixels, *opacity, x, y, packed_image.width, packed_image.height));
                }
            }
            surface.base_color_texture =
                binding(material, diffuse ? *diffuse : *opacity, derived(material, "Base color + opacity", packed_image));
            surface.alpha_blend = true;
        } else if (diffuse) {
            surface.base_color_texture = color_binding(material, *diffuse);
        }
        if (auto const* definition = map(material, "map_Ks", "specular_color_texture")) {
            surface.specular_color_texture = color_binding(material, *definition);
        }
        if (auto const* definition = map(material, "map_Ke", "emissive_texture")) {
            surface.emissive_texture = color_binding(material, *definition);
        }

        auto const* roughness = map(material, "map_Pr", "metallic_roughness_texture");
        auto const* shininess = map(material, "map_Ns", "metallic_roughness_texture");
        auto const* metalness = map(material, "map_Pm", "metallic_roughness_texture");
        if (!roughness && shininess) {
            roughness = shininess;
        }
        if ((roughness || metalness) && !std::ranges::contains(material.missing_bindings, "metallic_roughness_texture")) {
            surface.metallic_roughness_texture =
                metallic_roughness_map(material, roughness, metalness, roughness && roughness == shininess);
            if (roughness && (!material.explicit_roughness || roughness == shininess)) {
                surface.roughness = 1;
            }
            if (metalness && !material.explicit_metallic) {
                surface.metallic = 1;
            }
        }

        auto const* normal = map(material, "norm", "normal_texture");
        auto const* bump = map(material, "bump", "normal_texture");
        if (normal && bump) {
            throw std::invalid_argument("An MTL material has both a normal and a height map; combine them before import.");
        }
        if (normal || bump) {
            auto const& definition = normal ? *normal : *bump;
            auto const& input = *image(definition.path).pixels;
            auto        pixels = input;
            if (normal) {
                if (normal->base != 0 || normal->gain != 1 || normal->channel != 'l') {
                    throw std::invalid_argument("MTL normal maps do not support scalar channel adjustments.");
                }
                // OBJ's bottom-left UV convention is converted to top-left. Preserve the source +V normal-map direction.
                auto const& source = image(definition.path).source->bytes();
                bool const  two_channels = platform::is_dds_image(source) && platform::dds_image_info(source).channels == 2;
                reflect_normal_map_v(pixels, two_channels);
            } else {
                auto const address = [&](int coordinate, unsigned size) {
                    if (definition.address == TextureAddress::Clamp) {
                        return static_cast<unsigned>(std::clamp(coordinate, 0, static_cast<int>(size) - 1));
                    }
                    return static_cast<unsigned>((coordinate % static_cast<int>(size) + static_cast<int>(size)) % static_cast<int>(size));
                };
                for (unsigned y = 0; y < pixels.height; ++y) {
                    for (unsigned x = 0; x < pixels.width; ++x) {
                        auto const h = [&](int sx, int sy) {
                            return sample_scalar(input, definition, address(sx, input.width), address(sy, input.height), input.width,
                                                 input.height);
                        };
                        auto const dx =
                            (h(static_cast<int>(x) + 1, static_cast<int>(y)) - h(static_cast<int>(x) - 1, static_cast<int>(y))) *
                            input.width * 0.5;
                        auto const dy =
                            (h(static_cast<int>(x), static_cast<int>(y) + 1) - h(static_cast<int>(x), static_cast<int>(y) - 1)) *
                            input.height * 0.5;
                        auto const n = normalized(Vec3{-dx * definition.bump_scale, -dy * definition.bump_scale, 1});
                        auto const offset = (std::size_t(y) * pixels.width + x) * 4;
                        pixels.pixels[offset] = byte(n.x * 0.5 + 0.5);
                        pixels.pixels[offset + 1] = byte(n.y * 0.5 + 0.5);
                        pixels.pixels[offset + 2] = byte(n.z * 0.5 + 0.5);
                        pixels.pixels[offset + 3] = 255;
                    }
                }
            }
            surface.normal_texture = binding(material, definition, derived(material, "Normal", pixels));
            surface.normal_texture.color_space = TextureColorSpace::Linear;
            surface.normal_scale = normal ? normal->bump_scale : 1;
        }
    }

    struct SmoothKey {
        std::uint32_t position, group;
        bool operator==(SmoothKey const&) const = default;
    };
    struct SmoothHash {
        std::size_t operator()(SmoothKey key) const { return std::hash<std::uint64_t>{}((std::uint64_t(key.position) << 32U) | key.group); }
    };
    XMFLOAT2 uv(Corner const& item, UvTransform const& transform) const {
        if (item.uv == missing_index) {
            return {};
        }
        auto const source = uvs_[item.uv];
        auto const u = source.x * transform.scale_u + transform.offset_u;
        auto const v = 1 - (source.y * transform.scale_v + transform.offset_v);
        if (!std::isfinite(u) || !std::isfinite(v) || std::abs(u) > std::numeric_limits<float>::max() ||
            std::abs(v) > std::numeric_limits<float>::max()) {
            throw std::invalid_argument("An MTL texture transform produces unrepresentable UV coordinates.");
        }
        return {static_cast<float>(u), static_cast<float>(v)};
    }

    void append_section(CanonicalMesh& mesh, std::unordered_map<std::uint32_t, std::uint32_t>& points, Batch const& batch,
                        Material const& material) const {
        if (batch.corners.size() > missing_index - mesh.corners.size() || batch.faces.size() > missing_index - mesh.faces.size() ||
            batch.triangles.size() > missing_index - mesh.triangles.size()) {
            throw std::length_error("OBJ part exceeds the native topology index limit.");
        }
        auto const first_triangle = static_cast<std::uint32_t>(mesh.triangles.size());
        auto const section = static_cast<std::uint32_t>(mesh.sections.size());
        auto const uv0_transform = material.transforms.empty() ? UvTransform{} : material.transforms[0];
        auto const uv1_transform = material.transforms.size() == 2 ? material.transforms[1] : UvTransform{};
        bool       all_uvs = true;
        for (auto const& face : batch.faces) {
            auto const face_index = static_cast<std::uint32_t>(mesh.faces.size());
            auto const first_corner = static_cast<std::uint32_t>(mesh.corners.size());
            mesh.faces.push_back({.first_corner = first_corner,
                                  .corner_count = static_cast<std::uint32_t>(face.corner_count),
                                  .source_face = face.source_face,
                                  .smoothing = face.smoothing,
                                  .section = section});
            for (auto const& item : std::span(batch.corners).subspan(face.first_corner, face.corner_count)) {
                auto const [point, inserted] = points.try_emplace(item.position, static_cast<std::uint32_t>(mesh.points.size()));
                if (inserted) {
                    mesh.points.push_back({packed(reflected(positions_[item.position])), item.position});
                }
                auto const n = item.normal != missing_index ? normals_[item.normal]
                               : face.smoothing != 0        ? normalized(smooth_.at({item.position, face.smoothing}))
                                                            : normalized(face.normal);
                auto const source_uv = item.uv == missing_index ? Vec2{} : uvs_[item.uv];
                mesh.corners.push_back({.point = point->second,
                                        .source_uv = item.uv,
                                        .source_normal = item.normal,
                                        .normal = packed(reflected(n)),
                                        .source_uv_value = {static_cast<float>(source_uv.x), static_cast<float>(source_uv.y)},
                                        .uv = uv(item, uv0_transform),
                                        .uv1 = uv(item, uv1_transform)});
            }
            for (auto const& triangle : std::span(batch.triangles).subspan(face.first_triangle, face.triangle_count)) {
                // Reflection reverses native triangle winding and leaves the source loop ordered.
                std::array const corners{first_corner + triangle[0], first_corner + triangle[2], first_corner + triangle[1]};
                mesh.triangles.push_back({face_index, corners});
                all_uvs =
                    all_uvs && std::ranges::all_of(corners, [&](auto index) { return mesh.corners[index].source_uv != missing_index; });
            }
        }
        if (!all_uvs && !material.transforms.empty()) {
            throw std::invalid_argument("A textured OBJ material is used by a face corner without texture coordinates: " + material.name);
        }
        mesh.sections.push_back({.first_triangle = first_triangle,
                                 .triangle_count = static_cast<std::uint32_t>(batch.triangles.size()),
                                 .texcoord_mask = all_uvs ? (material.transforms.size() == 2 ? 3U : 1U) : 0U,
                                 .tangent_texcoord = material.surface.normal_texture.image ? material.surface.normal_texture.texcoord : 0});
    }

    void build_geometry() {
        std::unordered_map<std::string, std::size_t> name_counts;
        for (auto const& part : parts_) {
            ++name_counts[part.name];
        }
        std::unordered_map<std::string, std::shared_ptr<SurfaceMaterial const>> surfaces;
        Material                                                                fallback;
        fallback.name = "Default material";
        for (std::size_t part_index = 0; part_index < parts_.size(); ++part_index) {
            auto            part = std::move(parts_[part_index]);
            ModelMeshSource source{.name = part.name,
                                   .key = name_counts[part.name] == 1 ? "name:" + part.name : "index:" + std::to_string(part_index),
                                   .primitives = {}};
            auto            definition = std::make_shared<CanonicalMesh>();
            std::unordered_map<std::uint32_t, std::uint32_t> points;
            for (std::size_t slot = 0; slot < part.batches.size(); ++slot) {
                auto       batch = std::move(part.batches[slot]);
                auto const name = std::move(batch.name);
                auto       found = material_indices_.find(name);
                if (!name.empty() && found == material_indices_.end()) {
                    throw std::invalid_argument("OBJ usemtl references an undefined material: " + name);
                }
                auto& material = name.empty() ? fallback : materials_[found->second];
                auto [surface, fresh] = surfaces.try_emplace(name);
                if (fresh) {
                    prepare_material(material);
                    release_pixels();
                    surface->second = std::make_shared<SurfaceMaterial const>(material.surface);
                }
                append_section(*definition, points, batch, material);
                batch = {};
                auto mesh = std::make_shared<MeshAsset>(build_mesh_section(*definition, slot));
                mesh->source_mesh_name = part.name;
                mesh->source_name_unique = name_counts[part.name] == 1;
                auto const primitive = result_.meshes.size();
                source.primitives.push_back(primitive);
                staging_.stage(*mesh);
                result_.meshes.push_back(std::move(mesh));
                result_.material_sources.push_back({.name = material.name,
                                                    .key = name.empty() ? "default" : "name:" + name,
                                                    .surface = surface->second,
                                                    .metallic_roughness = material.metallic_roughness,
                                                    .missing_bindings = material.missing_bindings});
                result_.instances.push_back({.name = part.batches.size() == 1 ? part.name : part.name + " / " + material.name,
                                             .mesh = primitive,
                                             .transform = identity});
            }
            validate_canonical_mesh(*definition);
            source.canonical = std::move(definition);
            result_.mesh_sources.push_back(std::move(source));
            result_.nodes.push_back({.name = part.name, .parent = {}, .mesh = part_index, .transform = identity});
        }
    }

    std::unordered_map<SmoothKey, Vec3, SmoothHash> smooth_;
    std::size_t                                     zero_area_ = 0, collapsed_ = 0, partially_collapsed_ = 0, projected_polygons_ = 0;
    Path                                            file_;
    ModelSourceFile const&                          observer_;
    GeometryStaging                                 staging_;
    ModelSource                                     result_;
    std::size_t                                     decoded_image_bytes_ = 0;
    std::uint32_t                                   face_count_ = 0;
    platform::ScratchVector<Vec3>                   positions_, normals_;
    platform::ScratchVector<Vec2>                   uvs_;
    std::vector<Part>                               parts_;
    std::optional<std::size_t>                      active_part_;
    std::string                                     object_name_, group_name_, material_name_;
    std::uint32_t                                   smoothing_ = 0;
    std::unordered_set<Path>                        libraries_;
    std::vector<Material>                           materials_;
    std::unordered_map<std::string, std::size_t>    material_indices_;
    std::unordered_map<Path, Image>                 images_;
    std::unordered_set<Path>                        missing_images_;
};
} // namespace

ModelSource load_obj(std::filesystem::path const& path, ModelSourceFile const& observe, bool include_unused_images,
                     ModelImportOptions options) {
    return Reader(path, observe, options).read(include_unused_images);
}
} // namespace tajs::assets
