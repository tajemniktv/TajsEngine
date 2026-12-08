#include "engine/assets/ply.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tajs::assets {
namespace {
enum class Scalar { I8, U8, I16, U16, I32, U32, F32, F64 };
struct Property {
    std::string           name;
    Scalar                value;
    std::optional<Scalar> count;
};
struct Element {
    std::string           name;
    std::size_t           count = 0;
    std::vector<Property> properties;
};

[[noreturn]] void invalid(std::string const& message) { throw std::invalid_argument("PLY: " + message); }

Scalar scalar(std::string_view name) {
    if (name == "char" || name == "int8")
        return Scalar::I8;
    if (name == "uchar" || name == "uint8")
        return Scalar::U8;
    if (name == "short" || name == "int16")
        return Scalar::I16;
    if (name == "ushort" || name == "uint16")
        return Scalar::U16;
    if (name == "int" || name == "int32")
        return Scalar::I32;
    if (name == "uint" || name == "uint32")
        return Scalar::U32;
    if (name == "float" || name == "float32")
        return Scalar::F32;
    if (name == "double" || name == "float64")
        return Scalar::F64;
    invalid("unsupported property type " + std::string(name) + ".");
}

std::size_t checked_count(double value, std::size_t maximum) {
    if (!std::isfinite(value) || value < 0 || value > static_cast<double>(maximum) || value != std::floor(value)) {
        invalid("invalid or excessive element/list count.");
    }
    return static_cast<std::size_t>(value);
}

class Payload {
public:
    Payload(std::span<std::uint8_t const> bytes, bool ascii, bool big) : bytes_(bytes), ascii_(ascii), big_(big) {}
    double number(Scalar type) {
        if (ascii_) {
            while (offset_ < bytes_.size() && space(bytes_[offset_]))
                ++offset_;
            auto const first = offset_;
            while (offset_ < bytes_.size() && !space(bytes_[offset_]))
                ++offset_;
            if (first == offset_)
                invalid("truncated ASCII payload.");
            auto const* begin = reinterpret_cast<char const*>(bytes_.data() + first);
            auto const* end = reinterpret_cast<char const*>(bytes_.data() + offset_);
            double      value = 0;
            auto const  result = std::from_chars(begin, end, value);
            if (result.ec != std::errc{} || result.ptr != end)
                invalid("invalid numeric property.");
            if (type <= Scalar::U32 && (!std::isfinite(value) || value != std::floor(value)))
                invalid("a list/index integer is invalid or fractional.");
            return value;
        }
        switch (type) {
            case Scalar::I8:
                return read<std::int8_t>();
            case Scalar::U8:
                return read<std::uint8_t>();
            case Scalar::I16:
                return read<std::int16_t>();
            case Scalar::U16:
                return read<std::uint16_t>();
            case Scalar::I32:
                return read<std::int32_t>();
            case Scalar::U32:
                return read<std::uint32_t>();
            case Scalar::F32:
                return read<float>();
            case Scalar::F64:
                return read<double>();
        }
        invalid("invalid scalar type.");
    }
    void finish() {
        if (ascii_)
            while (offset_ < bytes_.size() && space(bytes_[offset_]))
                ++offset_;
        if (offset_ != bytes_.size())
            invalid("trailing payload does not match the declared elements.");
    }

private:
    static bool space(std::uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
    template <typename T> double read() {
        if (sizeof(T) > bytes_.size() - offset_)
            invalid("truncated binary payload.");
        std::array<std::uint8_t, sizeof(T)> storage{};
        std::copy_n(bytes_.begin() + static_cast<std::ptrdiff_t>(offset_), sizeof(T), storage.begin());
        offset_ += sizeof(T);
        if (big_ != (std::endian::native == std::endian::big))
            std::ranges::reverse(storage);
        T value{};
        std::memcpy(&value, storage.data(), sizeof(T));
        return static_cast<double>(value);
    }
    std::span<std::uint8_t const> bytes_;
    std::size_t                   offset_ = 0;
    bool                          ascii_, big_;
};

float finite_float(double value) {
    if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
        invalid("unrepresentable vertex coordinate.");
    return static_cast<float>(value);
}

// Triangulate general planar polygons with ear clipping. A fan would silently
// fill the outside of concave PLY faces.
void triangulate(MeshAsset& mesh, std::vector<std::uint32_t> face) {
    if (face.size() < 3)
        invalid("a face has fewer than three vertices.");
    for (auto index : face)
        if (index >= mesh.vertices.size())
            invalid("face vertex index is out of range.");
    // Zero-area triangles are legal source primitives and contribute no coverage.
    // Keep their indices exactly; triangulation is only needed for polygons.
    if (face.size() == 3) {
        mesh.indices.insert(mesh.indices.end(), face.begin(), face.end());
        return;
    }
    if (face.front() == face.back())
        face.pop_back();
    if (face.size() < 3)
        invalid("a face is degenerate.");
    std::array<double, 3> normal{};
    auto const            origin = mesh.vertices[face.front()].position;
    for (std::size_t i = 0; i < face.size(); ++i) {
        auto const a = mesh.vertices[face[i]].position;
        auto const b = mesh.vertices[face[(i + 1) % face.size()]].position;
        // Relative double-precision coordinates avoid cancellation for small
        // polygons translated far from the source origin.
        double const ax = double(a.x) - origin.x, ay = double(a.y) - origin.y, az = double(a.z) - origin.z;
        double const bx = double(b.x) - origin.x, by = double(b.y) - origin.y, bz = double(b.z) - origin.z;
        normal[0] += ay * bz - az * by;
        normal[1] += az * bx - ax * bz;
        normal[2] += ax * by - ay * bx;
    }
    unsigned const axis = std::abs(normal[0]) > std::abs(normal[1]) ? (std::abs(normal[0]) > std::abs(normal[2]) ? 0U : 2U)
                                                                    : (std::abs(normal[1]) > std::abs(normal[2]) ? 1U : 2U);
    auto const     point = [&](std::uint32_t i) {
        auto const p = mesh.vertices[i].position;
        return axis == 0   ? std::array<double, 2>{double(p.y) - origin.y, double(p.z) - origin.z}
               : axis == 1 ? std::array<double, 2>{double(p.z) - origin.z, double(p.x) - origin.x}
                           : std::array<double, 2>{double(p.x) - origin.x, double(p.y) - origin.y};
    };
    auto const cross = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        auto const p = point(a), q = point(b), r = point(c);
        return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0]);
    };
    double area = 0;
    for (std::size_t i = 0; i < face.size(); ++i) {
        auto const p = point(face[i]), q = point(face[(i + 1) % face.size()]);
        area += p[0] * q[1] - p[1] * q[0];
    }
    if (area == 0 || !std::isfinite(area))
        invalid("a face has no finite area.");
    double const sign = area > 0 ? 1 : -1;
    while (face.size() > 3) {
        bool found = false;
        for (std::size_t i = 0; i < face.size(); ++i) {
            auto const a = face[(i + face.size() - 1) % face.size()], b = face[i], c = face[(i + 1) % face.size()];
            if (cross(a, b, c) * sign <= 0)
                continue;
            bool inside = false;
            for (auto p : face) {
                if (p != a && p != b && p != c && cross(a, b, p) * sign >= 0 && cross(b, c, p) * sign >= 0 && cross(c, a, p) * sign >= 0) {
                    inside = true;
                    break;
                }
            }
            if (inside)
                continue;
            mesh.indices.insert(mesh.indices.end(), {a, b, c});
            face.erase(face.begin() + static_cast<std::ptrdiff_t>(i));
            found = true;
            break;
        }
        if (!found)
            invalid("cannot triangulate a self-intersecting or degenerate polygon.");
    }
    mesh.indices.insert(mesh.indices.end(), face.begin(), face.end());
}
} // namespace

MeshAsset decode_ply(std::span<std::uint8_t const> bytes) {
    constexpr std::size_t maximum_vertices = 16'000'000, maximum_faces = 32'000'000;
    std::size_t           offset = 0;
    auto const            line = [&]() {
        auto const first = offset;
        while (offset < bytes.size() && bytes[offset] != '\n')
            ++offset;
        if (offset == bytes.size() || offset > 1'048'576)
            invalid("missing or excessive header.");
        std::string text(reinterpret_cast<char const*>(bytes.data() + first), offset - first);
        ++offset;
        if (!text.empty() && text.back() == '\r')
            text.pop_back();
        return text;
    };
    if (line() != "ply")
        invalid("missing ply signature.");
    bool                 ascii = false, big = false, format = false;
    std::vector<Element> elements;
    for (;;) {
        auto const text = line();
        if (text == "end_header")
            break;
        std::istringstream words(text);
        std::string        command;
        words >> command;
        if (command.empty() || command == "comment" || command == "obj_info")
            continue;
        if (command == "format") {
            std::string name, version;
            words >> name >> version;
            if (format || version != "1.0")
                invalid("expected one version 1.0 format declaration.");
            ascii = name == "ascii";
            big = name == "binary_big_endian";
            if (!ascii && !big && name != "binary_little_endian")
                invalid("unsupported payload encoding.");
            format = true;
        } else if (command == "element") {
            std::string name;
            double      count = 0;
            if (!(words >> name >> count))
                invalid("malformed element declaration.");
            if (std::ranges::any_of(elements, [&](Element const& e) { return e.name == name; }))
                invalid("duplicate element.");
            elements.push_back({std::move(name), checked_count(count, maximum_faces), {}});
        } else if (command == "property") {
            if (elements.empty())
                invalid("property without an element.");
            std::string type, name;
            words >> type;
            std::optional<Scalar> count;
            if (type == "list") {
                words >> name >> type;
                count = scalar(name);
                if (*count == Scalar::F32 || *count == Scalar::F64)
                    invalid("list count type must be an integer.");
            }
            if (!(words >> name))
                invalid("malformed property declaration.");
            auto& properties = elements.back().properties;
            if (std::ranges::any_of(properties, [&](Property const& p) { return p.name == name; }))
                invalid("duplicate property.");
            properties.push_back({std::move(name), scalar(type), count});
        } else {
            invalid("unknown header directive " + command + ".");
        }
    }
    if (!format)
        invalid("missing format declaration.");
    auto const vertex = std::ranges::find(elements, "vertex", &Element::name);
    if (vertex == elements.end() || vertex->count == 0 || vertex->count > maximum_vertices)
        invalid("missing or excessive vertices.");
    auto const has = [&](std::string_view name) {
        return std::ranges::any_of(vertex->properties, [&](Property const& p) { return p.name == name && !p.count; });
    };
    if (!has("x") || !has("y") || !has("z"))
        invalid("vertices need scalar x/y/z positions.");
    if ((has("nx") || has("ny") || has("nz")) && !(has("nx") && has("ny") && has("nz")))
        invalid("incomplete vertex normals.");
    std::string const u_name = has("u") ? "u" : has("s") ? "s" : "texture_u";
    std::string const v_name = has("v") ? "v" : has("t") ? "t" : "texture_v";
    if (has(u_name) != has(v_name))
        invalid("incomplete vertex texture coordinates.");
    MeshAsset mesh;
    mesh.vertices.resize(vertex->count);
    mesh.texcoord_mask = has(u_name) ? 1U : 0U;
    std::vector<std::vector<std::uint32_t>> faces;
    Payload                                 payload(bytes.subspan(offset), ascii, big);
    std::size_t                             total_indices = 0;
    for (auto const& element : elements) {
        for (std::size_t i = 0; i < element.count; ++i) {
            std::vector<std::uint32_t> face;
            bool                       invalid_normal = false;
            for (auto const& property : element.properties) {
                if (property.count) {
                    auto const count = checked_count(payload.number(*property.count), 4096);
                    bool const indices = element.name == "face" && (property.name == "vertex_indices" || property.name == "vertex_index");
                    if (indices && (property.value == Scalar::F32 || property.value == Scalar::F64))
                        invalid("face indices must be integers.");
                    if (indices)
                        face.reserve(count);
                    for (std::size_t j = 0; j < count; ++j) {
                        auto const value = payload.number(property.value);
                        if (indices)
                            face.push_back(static_cast<std::uint32_t>(checked_count(value, mesh.vertices.size() - 1)));
                    }
                } else {
                    auto const value = payload.number(property.value);
                    if (element.name != "vertex")
                        continue;
                    auto& v = mesh.vertices[i];
                    if (property.name == "x")
                        v.position.x = finite_float(value);
                    else if (property.name == "y")
                        v.position.y = finite_float(value);
                    else if (property.name == "z")
                        v.position.z = finite_float(value);
                    else if (property.name == "nx" || property.name == "ny" || property.name == "nz") {
                        // Broken exporter normals carry no usable direction. Mark
                        // this vertex for geometric reconstruction; positions and
                        // UVs still require finite, representable source values.
                        bool const finite = std::isfinite(value) && std::abs(value) <= std::numeric_limits<float>::max();
                        invalid_normal |= !finite;
                        float const component = finite ? static_cast<float>(value) : 0.F;
                        if (property.name == "nx")
                            v.normal.x = component;
                        else if (property.name == "ny")
                            v.normal.y = component;
                        else
                            v.normal.z = component;
                    } else if (property.name == u_name)
                        v.uv.x = finite_float(value);
                    else if (property.name == v_name)
                        v.uv.y = finite_float(value);
                }
            }
            if (element.name == "vertex" && invalid_normal)
                mesh.vertices[i].normal = {};
            if (element.name == "face") {
                if (face.size() < 3 || total_indices > maximum_faces * 3 - (face.size() - 2) * 3)
                    invalid("missing or excessive face indices.");
                total_indices += (face.size() - 2) * 3;
                faces.push_back(std::move(face));
            }
        }
    }
    payload.finish();
    mesh.indices.reserve(total_indices);
    for (auto& face : faces)
        triangulate(mesh, std::move(face));
    if (mesh.indices.empty())
        invalid("no polygon faces.");
    return mesh;
}
} // namespace tajs::assets
