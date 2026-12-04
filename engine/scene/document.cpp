#include "engine/scene/document.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
using namespace DirectX;
using Point = XMFLOAT3;

constexpr EntityId exhausted_entity_id = std::numeric_limits<EntityId>::max();

struct RenderNumber {
    std::string_view name;
    float RenderSettings::*member;
    float minimum;
    float maximum;
};

constexpr RenderNumber render_numbers[] = {
    {"exposure_ev", &RenderSettings::exposure_ev, RenderSettings::min_exposure_ev, RenderSettings::max_exposure_ev},
    {"ao_radius", &RenderSettings::ao_radius, RenderSettings::min_ao_radius, RenderSettings::max_ao_radius},
    {"ao_intensity", &RenderSettings::ao_intensity, RenderSettings::min_ao_intensity, RenderSettings::max_ao_intensity},
    {"reflection_range", &RenderSettings::reflection_range,
     RenderSettings::min_reflection_range, RenderSettings::max_reflection_range},
    {"reflection_strength", &RenderSettings::reflection_strength,
     RenderSettings::min_reflection_strength, RenderSettings::max_reflection_strength},
    {"shadow_filter_scale", &RenderSettings::shadow_filter_scale,
     RenderSettings::min_shadow_filter_scale, RenderSettings::max_shadow_filter_scale}
};

Point read_point(std::istream &input) {
    Point point{};
    if (!(input >> point.x >> point.y >> point.z) ||
        !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
        throw std::runtime_error("Expected three finite numbers.");
    }
    return point;
}

Point read_color(std::istream &input) {
    const auto color = read_point(input);
    if (std::min({color.x, color.y, color.z}) < 0 || std::max({color.x, color.y, color.z}) > 1) {
        throw std::runtime_error("Color components must be between 0 and 1.");
    }
    return color;
}

std::uint64_t read_unsigned(std::istream &input, const char *message) {
    std::string token;
    std::uint64_t value = 0;
    input >> token;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value);
    if (error != std::errc{} || end != token.data() + token.size()) {
        throw std::runtime_error(message);
    }
    return value;
}

EntityId read_id(std::istream &input) {
    constexpr auto message = "Expected a positive integer ID.";
    const EntityId value = read_unsigned(input, message);
    if (value == 0) {
        throw std::runtime_error(message);
    }
    return value;
}

bool at_end(std::istream &input) {
    input >> std::ws;
    const auto next = input.peek();
    return next == '#' || next == std::char_traits<char>::eof();
}

void read_surface(std::istream &input, assets::SurfaceMaterial &material) {
    if (!(input >> material.roughness >> material.metallic) ||
        !std::isfinite(material.roughness) || !std::isfinite(material.metallic) ||
        std::min(material.roughness, material.metallic) < 0 ||
        std::max(material.roughness, material.metallic) > 1) {
        throw std::runtime_error("Roughness and metallic must be between 0 and 1.");
    }
}

void read_object_options(std::istream &input, SceneObject &object) {
    input >> std::ws;
    if (input.peek() == '"' && !(input >> std::quoted(object.name))) {
        throw std::runtime_error("Expected a closing quote for the object name.");
    }
    bool has_surface = false;
    while (!at_end(input)) {
        std::string option;
        input >> option;
        if (option == "surface" && !has_surface) {
            read_surface(input, object.material);
            has_surface = true;
        } else if (option == "id" && object.id == 0) {
            object.id = read_id(input);
            if (object.id == exhausted_entity_id) {
                throw std::runtime_error("Entity ID is reserved.");
            }
        } else {
            throw std::runtime_error("Expected one surface and one ID at most.");
        }
    }
}

bool read_flag(std::istream &input) {
    std::string token;
    input >> token;
    if (token == "true" || token == "1") {
        return true;
    }
    if (token == "false" || token == "0") {
        return false;
    }
    throw std::runtime_error("Expected true or false.");
}

void validate_render_number(const RenderNumber &number, float value) {
    if (!std::isfinite(value) || value < number.minimum || value > number.maximum) {
        throw std::runtime_error(std::format("{} must be between {} and {}.", number.name, number.minimum, number.maximum));
    }
}

void read_render_settings(std::istream &input, RenderSettings &settings) {
    std::unordered_set<std::string> names;
    while (!at_end(input)) {
        std::string name;
        input >> name;
        if (!names.insert(name).second) {
            throw std::runtime_error(std::format("Render setting '{}' appears twice.", name));
        }
        if (name == "shadow_technique") {
            constexpr auto message = "Shadow technique must be between 0 and 3.";
            const auto value = read_unsigned(input, message);
            if (value > RenderSettings::max_shadow_technique) {
                throw std::runtime_error(message);
            }
            settings.shadow_technique = static_cast<unsigned>(value);
        } else if (name == "ambient_occlusion") {
            settings.ambient_occlusion = read_flag(input);
        } else if (name == "screen_reflections") {
            settings.screen_reflections = read_flag(input);
        } else {
            const auto number = std::ranges::find(render_numbers, name, &RenderNumber::name);
            if (number == std::end(render_numbers)) {
                throw std::runtime_error(std::format("Unknown render setting '{}'.", name));
            }
            float value = 0;
            if (!(input >> value)) {
                throw std::runtime_error(std::format("Expected a value for '{}'.", name));
            }
            validate_render_number(*number, value);
            settings.*number->member = value;
        }
    }
}

void assign_legacy_ids(SceneDocument &document, const std::unordered_set<EntityId> &explicit_ids) {
    EntityId candidate = 1;
    EntityId highest = 0;
    for (auto &object : document.objects) {
        if (object.id == 0) {
            while (explicit_ids.contains(candidate)) {
                ++candidate;
            }
            if (candidate == exhausted_entity_id) {
                throw std::runtime_error("The scene has exhausted its entity IDs.");
            }
            object.id = candidate++;
        }
        highest = std::max(highest, object.id);
    }
    document.next_entity_id = std::max(document.next_entity_id, highest + 1);
}

void write_point(std::ostream &target, Point value) {
    target << value.x << ' ' << value.y << ' ' << value.z;
}

void validate_document_metadata(const SceneDocument &document) {
    std::unordered_set<EntityId> ids;
    for (const auto &object : document.objects) {
        if (object.id == 0 || object.id >= document.next_entity_id || !ids.insert(object.id).second) {
            throw std::runtime_error("Scene object IDs must be unique, positive, and less than the next entity ID.");
        }
    }
    if (document.next_entity_id == 0) {
        throw std::runtime_error("Expected a positive next entity ID.");
    }
    if (document.render_settings.shadow_technique > RenderSettings::max_shadow_technique) {
        throw std::runtime_error("Shadow technique must be between 0 and 3.");
    }
    for (const auto &number : render_numbers) {
        validate_render_number(number, document.render_settings.*number.member);
    }
}
} // namespace

DirectX::XMVECTOR Camera::forward() const {
    const float horizontal = std::cos(pitch);
    return XMVectorSet(std::sin(yaw) * horizontal, std::sin(pitch), std::cos(yaw) * horizontal, 0);
}

DirectX::XMMATRIX Camera::view() const {
    return XMMatrixLookToLH(XMLoadFloat3(&position), forward(), XMVectorSet(0, 1, 0, 0));
}

DirectX::XMMATRIX Camera::projection(float aspect) {
    return XMMatrixPerspectiveFovLH(XM_PIDIV4 * 1.25f, aspect, near_clip, far_clip);
}

void Camera::move(float forward_distance, float right_distance, float up_distance) {
    const auto right = XMVectorSet(std::cos(yaw), 0, -std::sin(yaw), 0);
    const auto offset = forward() * forward_distance + right * right_distance +
                        XMVectorSet(0, up_distance, 0, 0);
    XMStoreFloat3(&position, XMLoadFloat3(&position) + offset);
}

void Camera::turn(float yaw_delta, float pitch_delta) {
    yaw = std::remainder(yaw + yaw_delta, XM_2PI);
    pitch = std::clamp(pitch + pitch_delta, -1.55f, 1.55f);
}

EntityId allocate_entity_id(SceneDocument &document) {
    if (document.next_entity_id == 0 || document.next_entity_id == exhausted_entity_id) {
        throw std::runtime_error("The scene has exhausted its entity IDs.");
    }
    return document.next_entity_id++;
}

Bounds object_bounds(const SceneObject &object) {
    const auto [x, y, z] = object.position;
    const auto [width, height, depth] = object.size;
    if (object.shape == Shape::Column) {
        return {{x - width, y, z - width}, {x + width, y + height, z + width}};
    }
    return {{x - width / 2, y - height / 2, z - depth / 2}, {x + width / 2, y + height / 2, z + depth / 2}};
}

SceneDocument read_scene(const std::filesystem::path &path) {
    std::ifstream source(path);
    if (!source) {
        throw std::runtime_error("Could not open the scene file.");
    }
    SceneDocument document;
    bool has_camera = false;
    bool has_light = false;
    bool has_render_settings = false;
    bool has_next_id = false;
    std::unordered_set<EntityId> explicit_ids;
    std::string line;
    unsigned line_number = 0;
    while (std::getline(source, line)) {
        if (++line_number == 1 && line.starts_with("\xEF\xBB\xBF")) {
            line.erase(0, 3);
        }
        std::istringstream input(line);
        input.imbue(std::locale::classic());
        std::string kind;
        if (!(input >> kind) || kind.starts_with('#')) {
            continue;
        }
        try {
            if (kind == "camera") {
                if (has_camera) {
                    throw std::runtime_error("A scene has one default camera.");
                }
                document.camera.position = read_point(input);
                const Point target = read_point(input);
                const auto direction = XMLoadFloat3(&target) - XMLoadFloat3(&document.camera.position);
                if (XMVectorGetX(XMVector3LengthSq(direction)) < 0.000001f) {
                    throw std::runtime_error("Camera position and target must differ.");
                }
                Point unit{};
                XMStoreFloat3(&unit, XMVector3Normalize(direction));
                document.camera.turn(std::atan2(unit.x, unit.z), std::asin(std::clamp(unit.y, -1.0f, 1.0f)));
                has_camera = true;
            } else if (kind == "light") {
                const Point direction = read_point(input);
                if (has_light || XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&direction))) < 0.000001f) {
                    throw std::runtime_error("Expected one nonzero light direction.");
                }
                document.direction_to_light = direction;
                has_light = true;
            } else if (kind == "render" && !has_render_settings) {
                read_render_settings(input, document.render_settings);
                has_render_settings = true;
            } else if (kind == "next_id" && !has_next_id) {
                document.next_entity_id = read_id(input);
                has_next_id = true;
            } else if (kind == "box" || kind == "column") {
                SceneObject object;
                object.position = read_point(input);
                if (kind == "box") {
                    object.size = read_point(input);
                    if (std::min({object.size.x, object.size.y, object.size.z}) <= 0) {
                        throw std::runtime_error("Box dimensions must be positive.");
                    }
                } else {
                    object.shape = Shape::Column;
                    float radius = 0;
                    float height = 0;
                    if (!(input >> radius >> height) || !std::isfinite(radius) || !std::isfinite(height) ||
                        radius <= 0 || height <= 0) {
                        throw std::runtime_error("Column radius and height must be finite and positive.");
                    }
                    object.size = {radius, height, radius};
                }
                object.material.base_color = read_color(input);
                read_object_options(input, object);
                if (object.id != 0 && !explicit_ids.insert(object.id).second) {
                    throw std::runtime_error(std::format("Duplicate entity ID {}.", object.id));
                }
                document.objects.push_back(std::move(object));
            } else {
                throw std::runtime_error("Unknown or repeated scene statement.");
            }
            if (!at_end(input)) {
                throw std::runtime_error("Unexpected values at end of line.");
            }
        } catch (const std::runtime_error &error) {
            throw std::runtime_error(std::format("Scene line {}: {}", line_number, error.what()));
        }
    }
    if (source.bad()) {
        throw std::runtime_error("Could not finish reading the scene.");
    }
    if (!has_camera || !has_light) {
        throw std::runtime_error("A scene needs a camera and a light.");
    }
    assign_legacy_ids(document, explicit_ids);
    return document;
}

void write_scene(std::ostream &target, const SceneDocument &document) {
    validate_document_metadata(document);
    target.imbue(std::locale::classic());
    target << std::setprecision(std::numeric_limits<float>::max_digits10) << "camera ";
    write_point(target, document.camera.position);
    target << "   ";
    Point look_target;
    XMStoreFloat3(&look_target, XMLoadFloat3(&document.camera.position) + document.camera.forward());
    write_point(target, look_target);
    target << "\nlight ";
    write_point(target, document.direction_to_light);

    const auto &settings = document.render_settings;
    target << "\nrender shadow_technique " << settings.shadow_technique
           << " ambient_occlusion " << (settings.ambient_occlusion ? "true" : "false")
           << " screen_reflections " << (settings.screen_reflections ? "true" : "false");
    for (const auto &number : render_numbers) {
        target << ' ' << number.name << ' ' << settings.*number.member;
    }
    target << "\nnext_id " << document.next_entity_id << "\n\n";

    for (const auto &object : document.objects) {
        target << (object.shape == Shape::Box ? "box " : "column ");
        write_point(target, object.position);
        target << "   ";
        if (object.shape == Shape::Box) {
            write_point(target, object.size);
        } else {
            target << object.size.x << ' ' << object.size.y;
        }
        target << "   ";
        write_point(target, object.material.base_color);
        if (!object.name.empty()) {
            target << "   " << std::quoted(object.name);
        }
        if (object.material.roughness != assets::SurfaceMaterial{}.roughness || object.material.metallic != 0) {
            target << "   surface " << object.material.roughness << ' ' << object.material.metallic;
        }
        target << "   id " << object.id << '\n';
    }
}

} // namespace tajs::scene
