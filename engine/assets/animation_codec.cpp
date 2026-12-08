#include "engine/assets/animation_codec.h"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace tajs::assets {
namespace {
using Json = nlohmann::json;
constexpr std::array<std::string_view, 3> interpolations{"step", "linear", "cubic_spline"};
constexpr std::array<std::string_view, 4> targets{"node", "camera", "light", "material"};

template <class T, std::size_t N> T enumeration(Json const& value, std::array<std::string_view, N> const& names) {
    auto const name = value.get<std::string>();
    auto const found = std::ranges::find(names, name);
    if (found == names.end()) {
        throw std::invalid_argument("A native animation enum value is unknown.");
    }
    return static_cast<T>(found - names.begin());
}

template <std::size_t N> std::array<float, N> numbers(Json const& value) {
    if (!value.is_array() || value.size() != N) {
        throw std::invalid_argument("A native animation vector has an invalid shape.");
    }
    return value.get<std::array<float, N>>();
}

std::uint32_t index(Json const& value) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument("A native animation index is not a representable unsigned number.");
    }
    return value.get<std::uint32_t>();
}

Json matrix(DirectX::XMFLOAT4X4 const& value) {
    Json result = Json::array();
    for (auto const& row : value.m) {
        for (auto const component : row) {
            result.push_back(component);
        }
    }
    return result;
}
} // namespace

Json encode_animation_asset(AnimationSetAsset const& animation) {
    validate_animation_set(animation);
    Json result{{"animation_version", 1U},
                {"nodes", Json::array()},
                {"skins", Json::array()},
                {"clips", Json::array()},
                {"materials", Json::array()},
                {"camera_count", animation.camera_count},
                {"light_count", animation.light_count}};
    for (auto const& node : animation.nodes) {
        Json value{{"name", node.name},
                   {"translation", {node.translation.x, node.translation.y, node.translation.z}},
                   {"rotation", {node.rotation.x, node.rotation.y, node.rotation.z, node.rotation.w}},
                   {"scale", {node.scale.x, node.scale.y, node.scale.z}},
                   {"matrix", matrix(node.local_transform)},
                   {"matrix_authored", node.matrix_authored},
                   {"weights", node.morph_weights}};
        if (node.parent) {
            value["parent"] = *node.parent;
        }
        if (node.skin) {
            value["skin"] = *node.skin;
        }
        if (node.camera) {
            value["camera"] = *node.camera;
        }
        if (node.light) {
            value["light"] = *node.light;
            value["light_intensity"] = node.light_intensity;
        }
        result["nodes"].push_back(std::move(value));
    }
    for (auto const& skin : animation.skins) {
        Json value{{"name", skin.name}, {"joints", skin.joints}, {"inverse_bind_matrices", Json::array()}};
        for (auto const& transform : skin.inverse_bind_matrices) {
            value["inverse_bind_matrices"].push_back(matrix(transform));
        }
        result["skins"].push_back(std::move(value));
    }
    for (auto const& clip : animation.clips) {
        Json value{{"name", clip.name}, {"key", clip.key}, {"duration_seconds", clip.duration_seconds}, {"tracks", Json::array()}};
        for (auto const& track : clip.tracks) {
            value["tracks"].push_back({{"target", targets.at(static_cast<std::size_t>(track.target))},
                                       {"index", track.index},
                                       {"property", track.property},
                                       {"interpolation", interpolations.at(static_cast<std::size_t>(track.interpolation))},
                                       {"components", track.components},
                                       {"times", track.times},
                                       {"values", track.values}});
        }
        result["clips"].push_back(std::move(value));
    }
    for (auto const material : animation.materials) {
        result["materials"].push_back(material ? Json(asset_id_string(material)) : Json{});
    }
    return result;
}

AnimationSetAsset decode_animation_asset(Json const& value) {
    if (value.at("animation_version") != 1U || !value.at("nodes").is_array() || !value.at("skins").is_array() ||
        !value.at("clips").is_array() || !value.at("materials").is_array()) {
        throw std::invalid_argument("Unsupported native animation layout.");
    }
    AnimationSetAsset result;
    result.camera_count = index(value.at("camera_count"));
    result.light_count = index(value.at("light_count"));
    for (auto const& entry : value.at("nodes")) {
        AnimationNode node;
        node.name = entry.at("name").get<std::string>();
        auto const translation = numbers<3>(entry.at("translation"));
        auto const rotation = numbers<4>(entry.at("rotation"));
        auto const scale = numbers<3>(entry.at("scale"));
        auto const local = numbers<16>(entry.at("matrix"));
        node.translation = {translation[0], translation[1], translation[2]};
        node.rotation = {rotation[0], rotation[1], rotation[2], rotation[3]};
        node.scale = {scale[0], scale[1], scale[2]};
        node.local_transform = DirectX::XMFLOAT4X4(local.data());
        node.matrix_authored = entry.at("matrix_authored").get<bool>();
        node.morph_weights = entry.at("weights").get<std::vector<float>>();
        if (entry.contains("parent")) {
            node.parent = index(entry.at("parent"));
        }
        if (entry.contains("skin")) {
            node.skin = index(entry.at("skin"));
        }
        if (entry.contains("camera")) {
            node.camera = index(entry.at("camera"));
        }
        if (entry.contains("light")) {
            node.light = index(entry.at("light"));
            node.light_intensity = entry.at("light_intensity").get<float>();
        }
        result.nodes.push_back(std::move(node));
    }
    for (auto const& entry : value.at("skins")) {
        AnimationSkin skin{.name = entry.at("name").get<std::string>(), .joints = {}, .inverse_bind_matrices = {}};
        for (auto const& joint : entry.at("joints")) {
            skin.joints.push_back(index(joint));
        }
        for (auto const& transform : entry.at("inverse_bind_matrices")) {
            auto const values = numbers<16>(transform);
            skin.inverse_bind_matrices.emplace_back(values.data());
        }
        result.skins.push_back(std::move(skin));
    }
    for (auto const& entry : value.at("clips")) {
        AnimationClip clip{.name = entry.at("name").get<std::string>(),
                           .key = entry.at("key").get<std::string>(),
                           .duration_seconds = entry.at("duration_seconds").get<float>(),
                           .tracks = {}};
        for (auto const& track : entry.at("tracks")) {
            clip.tracks.push_back({.target = enumeration<AnimationTarget>(track.at("target"), targets),
                                   .index = index(track.at("index")),
                                   .property = track.at("property").get<std::string>(),
                                   .interpolation = enumeration<AnimationInterpolation>(track.at("interpolation"), interpolations),
                                   .components = index(track.at("components")),
                                   .times = track.at("times").get<std::vector<float>>(),
                                   .values = track.at("values").get<std::vector<float>>()});
        }
        result.clips.push_back(std::move(clip));
    }
    for (auto const& material : value.at("materials")) {
        result.materials.push_back(material.is_null() ? AssetId{} : parse_asset_id(material.get<std::string>()));
    }
    validate_animation_set(result);
    return result;
}
} // namespace tajs::assets
