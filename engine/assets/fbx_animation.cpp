#include "engine/assets/fbx_animation.h"

#include <ufbx/ufbx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {
constexpr std::size_t maximum_bytes = 1ULL << 30;
constexpr std::size_t maximum_values = maximum_bytes / sizeof(float);

float finite(double value) {
    if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
        throw std::invalid_argument("FBX animation contains a nonfinite or unrepresentable value.");
    }
    return static_cast<float>(value);
}
std::string name(ufbx_string value, std::string fallback) {
    return value.length ? std::string(value.data, value.length) : std::move(fallback);
}
std::array<float, 3> translation(ufbx_vec3 value) { return {finite(value.x), finite(value.y), finite(-value.z)}; }
std::array<float, 3> scaling(ufbx_vec3 value) { return {finite(value.x), finite(value.y), finite(value.z)}; }
std::array<float, 4> rotation(ufbx_quat value) { return {finite(-value.x), finite(-value.y), finite(value.z), finite(value.w)}; }
DirectX::XMFLOAT3 vector(ufbx_vec3 value) {
    auto v = translation(value);
    return {v[0], v[1], v[2]};
}
DirectX::XMFLOAT4X4 matrix(ufbx_matrix const& m) {
    return {finite(m.m00),  finite(m.m10),  finite(-m.m20), 0, finite(m.m01), finite(m.m11), finite(-m.m21), 0,
            finite(-m.m02), finite(-m.m12), finite(m.m22),  0, finite(m.m03), finite(m.m13), finite(-m.m23), 1};
}
void rest(AnimationNode& destination, ufbx_transform const& value) {
    auto const t = translation(value.translation), s = scaling(value.scale);
    auto const q = rotation(value.rotation);
    destination.translation = {t[0], t[1], t[2]};
    destination.rotation = {q[0], q[1], q[2], q[3]};
    destination.scale = {s[0], s[1], s[2]};
    destination.local_transform = matrix(ufbx_transform_to_matrix(&value));
}
std::string error_text(ufbx_error const& error) {
    std::array<char, 2048> output{};
    ufbx_format_error(output.data(), output.size(), &error);
    return output.data();
}

// Native morph arrays can express FBX progressive targets exactly once
// each independent channel is expanded into weights for its in-between shapes.
std::vector<float> progressive_weights(ufbx_blend_channel const& channel, double value) {
    static_cast<void>(finite(value));
    std::vector<float> result(channel.keyframes.count);
    if (value == 0 || channel.keyframes.count == 0)
        return result;
    struct Anchor {
        double                     weight;
        std::optional<std::size_t> target;
    };
    std::vector<Anchor> anchors{{0, {}}};
    for (std::size_t i = 0; i < channel.keyframes.count; ++i) {
        if (channel.keyframes.data[i].target_weight != 0)
            anchors.push_back({channel.keyframes.data[i].target_weight, i});
    }
    if (anchors.size() == 1)
        return result;
    std::ranges::sort(anchors, {}, &Anchor::weight);
    auto right =
        std::upper_bound(anchors.begin(), anchors.end(), value, [](double weight, Anchor const& anchor) { return weight < anchor.weight; });
    if (right == anchors.begin())
        ++right;
    if (right == anchors.end())
        --right;
    auto const&  a = *(right - 1);
    auto const&  b = *right;
    double const factor = (value - a.weight) / (b.weight - a.weight);
    if (a.target)
        result[*a.target] = finite(1 - factor);
    if (b.target)
        result[*b.target] = finite(factor);
    return result;
}

float key_time(double time, ufbx_baked_key_flags flags) {
    float result = finite(time);
    if (flags & UFBX_BAKED_KEY_STEP_LEFT)
        result = std::nextafter(result, -std::numeric_limits<float>::infinity());
    if (flags & UFBX_BAKED_KEY_STEP_RIGHT)
        result = std::nextafter(result, std::numeric_limits<float>::infinity());
    return result;
}
double evaluation_time(double time, ufbx_baked_key_flags flags) {
    if (flags & UFBX_BAKED_KEY_STEP_LEFT)
        return std::nextafter(time, -std::numeric_limits<double>::infinity());
    if (flags & UFBX_BAKED_KEY_STEP_RIGHT)
        return std::nextafter(time, std::numeric_limits<double>::infinity());
    return time;
}
} // namespace

struct FbxAnimationImport::Impl {
    struct Deformation {
        ufbx_node const*                       node = nullptr;
        std::uint32_t                          source_node = 0;
        std::vector<std::uint32_t>             cluster_palette;
        std::uint32_t                          unweighted_joint = 0;
        std::vector<ufbx_blend_channel const*> channels;
        std::vector<ufbx_blend_shape const*>   shapes;
    };

    ModelSource&                         result;
    ufbx_scene const&                    scene;
    std::function<void(std::string)>     diagnostic;
    std::map<std::uint32_t, Deformation> meshes;
    std::size_t                          deformation_bytes = 0, animation_values = 0;

    Impl(ModelSource& result, ufbx_scene const& scene, std::function<void(std::string)> diagnostic)
        : result(result), scene(scene), diagnostic(std::move(diagnostic)) {
        if (!scene.anim_stacks.count && !scene.anim_curves.count && !scene.skin_deformers.count && !scene.blend_deformers.count)
            return;
        if (scene.nodes.count > std::numeric_limits<std::uint32_t>::max())
            throw std::invalid_argument("FBX animation has too many nodes.");
        result.animation = std::make_shared<AnimationSetAsset>();
        result.animation->nodes.resize(scene.nodes.count);
        for (auto const* node : scene.nodes) {
            auto& destination = result.animation->nodes.at(node->typed_id);
            destination.name = name(node->name, "FBX Node " + std::to_string(node->typed_id));
            if (node->parent)
                destination.parent = node->parent->typed_id;
            rest(destination, node->local_transform);
        }
    }

    void budget(std::size_t amount) {
        if (amount > maximum_bytes - deformation_bytes)
            throw std::invalid_argument("FBX skin/morph streams exceed the 1 GiB import budget.");
        deformation_bytes += amount;
    }
    std::uint32_t alias_joint(std::uint32_t parent, std::string name) {
        AnimationNode node;
        node.name = std::move(name);
        node.parent = parent;
        auto const index = result.animation->nodes.size();
        if (index >= std::numeric_limits<std::uint32_t>::max())
            throw std::invalid_argument("FBX animation has too many binding nodes.");
        result.animation->nodes.push_back(std::move(node));
        return static_cast<std::uint32_t>(index);
    }

    void bind_mesh(ModelNode& destination, ufbx_node const& node, bool geometry_child) {
        if (!result.animation)
            return;
        auto source_node = node.typed_id;
        if (geometry_child) {
            AnimationNode geometry;
            geometry.name = destination.name;
            geometry.parent = node.typed_id;
            geometry.local_transform = destination.transform;
            geometry.matrix_authored = true;
            source_node = static_cast<std::uint32_t>(result.animation->nodes.size());
            result.animation->nodes.push_back(std::move(geometry));
        }
        destination.animation_node = source_node;
        Deformation data{.node = &node, .source_node = source_node, .cluster_palette = {}, .channels = {}, .shapes = {}};
        auto const& mesh = *node.mesh;
        if (mesh.skin_deformers.count > 1) {
            throw std::invalid_argument(
                "FBX stacked skin deformers require an evaluated deformation cache; native skinning currently supports one skin deformer per mesh.");
        }
        if (mesh.skin_deformers.count) {
            auto const& source = *mesh.skin_deformers.data[0];
            if (source.skinning_method != UFBX_SKINNING_METHOD_LINEAR && source.skinning_method != UFBX_SKINNING_METHOD_RIGID) {
                diagnostic(
                    "FBX dual-quaternion skinning is converted to native linear blend skinning with all influences; twisting deformation can differ.");
            }
            AnimationSkin skin;
            skin.name = name(source.name, destination.name + " Skin");
            std::set<std::uint32_t> joints;
            for (auto const* cluster : source.clusters) {
                if (!cluster->bone_node)
                    throw std::invalid_argument("FBX skin cluster has no bone node.");
                auto joint = cluster->bone_node->typed_id;
                if (!joints.insert(joint).second)
                    joint = alias_joint(joint, skin.name + " Bind " + std::to_string(skin.joints.size()));
                data.cluster_palette.push_back(static_cast<std::uint32_t>(skin.joints.size()));
                skin.joints.push_back(joint);
                skin.inverse_bind_matrices.push_back(matrix(cluster->geometry_to_bone));
            }
            // FBX permits vertices with no skin weights. A mesh-space identity
            // joint preserves them while sharing the normal runtime skin path.
            data.unweighted_joint = static_cast<std::uint32_t>(skin.joints.size());
            auto fallback = source_node;
            if (joints.contains(fallback))
                fallback = alias_joint(fallback, skin.name + " Unweighted");
            skin.joints.push_back(fallback);
            skin.inverse_bind_matrices.push_back(matrix(ufbx_identity_matrix));
            auto const index = static_cast<std::uint32_t>(result.animation->skins.size());
            result.animation->skins.push_back(std::move(skin));
            result.animation->nodes[source_node].skin = index;
        }
        std::vector<float> default_weights;
        for (auto const* deformer : mesh.blend_deformers) {
            for (auto const* channel : deformer->channels) {
                if (!channel->keyframes.count)
                    continue;
                data.channels.push_back(channel);
                double previous = -std::numeric_limits<double>::infinity();
                for (auto const& key : channel->keyframes) {
                    if (!key.shape || !std::isfinite(key.target_weight) || key.target_weight <= previous) {
                        throw std::invalid_argument("FBX progressive blend targets need finite, strictly increasing target weights.");
                    }
                    previous = key.target_weight;
                    data.shapes.push_back(key.shape);
                }
                auto const weights = progressive_weights(*channel, channel->weight);
                default_weights.insert(default_weights.end(), weights.begin(), weights.end());
            }
        }
        if (data.shapes.size() > 65'536)
            throw std::invalid_argument("FBX mesh has too many morph targets.");
        result.animation->nodes[source_node].morph_weights = std::move(default_weights);
        meshes.emplace(node.typed_id, std::move(data));
    }

    void deformers(MeshAsset& destination, ufbx_node const& node, std::span<std::uint32_t const> control_points) {
        if (!result.animation)
            return;
        auto const& data = meshes.at(node.typed_id);
        if (control_points.size() != destination.vertices.size())
            throw std::logic_error("FBX deformation vertex mapping disagrees with geometry.");
        auto const& mesh = *node.mesh;
        if (mesh.skin_deformers.count) {
            auto const& skin = *mesh.skin_deformers.data[0];
            budget(control_points.size() * sizeof(MeshSkinVertex));
            destination.skin_vertices.reserve(control_points.size());
            for (auto const point : control_points) {
                auto const vertex = point < skin.vertices.count ? skin.vertices.data[point] : ufbx_skin_vertex{};
                if (vertex.weight_begin > skin.weights.count || vertex.num_weights > skin.weights.count - vertex.weight_begin) {
                    throw std::invalid_argument("FBX skin influence range is invalid.");
                }
                double total = 0;
                for (std::size_t i = 0; i < vertex.num_weights; ++i) {
                    auto const& weight = skin.weights.data[vertex.weight_begin + i];
                    if (!std::isfinite(weight.weight) || weight.weight < 0 || weight.cluster_index >= data.cluster_palette.size()) {
                        throw std::invalid_argument("FBX skin has an invalid joint or weight.");
                    }
                    total += weight.weight;
                }
                MeshSkinVertex range{static_cast<std::uint32_t>(destination.skin_influences.size()), 0};
                if (!(total > 0)) {
                    budget(sizeof(MeshSkinInfluence));
                    destination.skin_influences.push_back({data.unweighted_joint, 1});
                    range.count = 1;
                } else {
                    for (std::size_t i = 0; i < vertex.num_weights; ++i) {
                        auto const& weight = skin.weights.data[vertex.weight_begin + i];
                        if (weight.weight == 0)
                            continue;
                        budget(sizeof(MeshSkinInfluence));
                        destination.skin_influences.push_back({data.cluster_palette[weight.cluster_index], finite(weight.weight / total)});
                        ++range.count;
                    }
                }
                destination.skin_vertices.push_back(range);
            }
        }
        for (auto const* shape : data.shapes) {
            MeshMorphTarget target;
            target.name = name(shape->name, "FBX Morph " + std::to_string(destination.morph_targets.size()));
            budget(control_points.size() * sizeof(DirectX::XMFLOAT3));
            target.positions.reserve(control_points.size());
            if (shape->normal_offsets.count) {
                budget(control_points.size() * sizeof(DirectX::XMFLOAT3));
                target.normals.reserve(control_points.size());
            }
            for (auto const point : control_points) {
                auto const index = ufbx_get_blend_shape_offset_index(shape, point);
                ufbx_vec3  position{}, normal{};
                if (index != UFBX_NO_INDEX) {
                    double const weight = index < shape->offset_weights.count ? shape->offset_weights.data[index] : 1;
                    auto const   offset = shape->position_offsets.data[index];
                    position = {{{offset.x * weight, offset.y * weight, offset.z * weight}}};
                    if (index < shape->normal_offsets.count) {
                        auto const offset = shape->normal_offsets.data[index];
                        normal = {{{offset.x * weight, offset.y * weight, offset.z * weight}}};
                    }
                }
                target.positions.push_back(vector(position));
                if (shape->normal_offsets.count)
                    target.normals.push_back(vector(normal));
            }
            destination.morph_targets.push_back(std::move(target));
        }
        if (!data.shapes.empty()) {
            destination.recompute_deformed_normals = true;
            diagnostic("FBX morphed normal/tangent frames are regenerated from deformed triangles while retaining source vertex seams.");
        }
        validate_mesh_deformation(destination);
    }

    void append(AnimationClip& clip, AnimationTrack track) {
        if (track.values.size() > maximum_values - animation_values ||
            track.times.size() > maximum_values - animation_values - track.values.size()) {
            throw std::invalid_argument("FBX animation samples exceed the 1 GiB import budget.");
        }
        animation_values += track.times.size() + track.values.size();
        clip.tracks.push_back(std::move(track));
    }

    template <class Keys, class Convert, class Evaluate>
    void track(AnimationClip& clip, std::uint32_t index, std::string property, Keys const& keys, Convert convert, Evaluate evaluate) {
        if (!keys.count)
            return;
        AnimationTrack destination;
        destination.index = index;
        destination.property = std::move(property);
        destination.components = static_cast<std::uint32_t>(convert(keys.data[0].value).size());
        if (keys.count > maximum_values / (destination.components + 1))
            throw std::invalid_argument("FBX animation track exceeds the sample budget.");
        auto const add = [&](float time, auto const& value) {
            if (time < 0 || time > clip.duration_seconds)
                return;
            auto const converted = convert(value);
            if (!destination.times.empty() && time <= destination.times.back()) {
                auto const previous = destination.values.end() - destination.components;
                if (time == destination.times.back() && std::equal(converted.begin(), converted.end(), previous))
                    return;
                throw std::invalid_argument(
                    "FBX animation keys or stepped boundaries cannot be distinguished at native float time precision.");
            }
            destination.times.push_back(time);
            destination.values.insert(destination.values.end(), converted.begin(), converted.end());
        };
        if (keys.data[0].time != 0)
            add(0, evaluate(0));
        for (auto const& key : keys)
            add(key_time(key.time, key.flags), key.value);
        if (destination.times.empty())
            add(0, evaluate(0));
        append(clip, std::move(destination));
    }

    void morph_tracks(AnimationClip& clip, ufbx_baked_anim& bake) {
        for (auto const& [source, data] : meshes) {
            static_cast<void>(source);
            if (data.channels.empty())
                continue;
            std::vector<ufbx_baked_prop const*> channels;
            std::map<float, double>             times;
            times.emplace(0, 0);
            times.emplace(clip.duration_seconds, clip.duration_seconds);
            bool animated = false;
            for (auto const* channel : data.channels) {
                ufbx_baked_prop const* property = nullptr;
                if (auto const* element = ufbx_find_baked_element_by_element_id(&bake, channel->element_id)) {
                    for (auto const& candidate : element->props) {
                        if (std::string_view(candidate.name.data, candidate.name.length) == "DeformPercent")
                            property = &candidate;
                    }
                }
                channels.push_back(property);
                if (!property || !property->keys.count)
                    continue;
                animated = true;
                for (auto const& key : property->keys) {
                    float const time = key_time(key.time, key.flags);
                    if (time >= 0 && time <= clip.duration_seconds)
                        times.insert_or_assign(time, evaluation_time(key.time, key.flags));
                }
                // Progressive target transitions can fall between the baked
                // channel keys. Add those crossings so native linear blending
                // does not blend through an in-between target prematurely.
                for (std::size_t i = 1; i < property->keys.count; ++i) {
                    auto const& a = property->keys.data[i - 1];
                    auto const& b = property->keys.data[i];
                    if (b.time <= a.time || b.value.x == a.value.x)
                        continue;
                    auto crossing = [&](double value) {
                        double const fraction = (value * 100 - a.value.x) / (b.value.x - a.value.x);
                        if (fraction <= 0 || fraction >= 1)
                            return;
                        double const exact = std::lerp(a.time, b.time, fraction);
                        float const  time = finite(exact);
                        if (time >= 0 && time <= clip.duration_seconds)
                            times.try_emplace(time, exact);
                    };
                    crossing(0);
                    for (auto const& key : channel->keyframes)
                        crossing(key.target_weight);
                }
            }
            if (!animated)
                continue;
            if (times.size() > (maximum_values - animation_values) / (data.shapes.size() + 1)) {
                throw std::invalid_argument("FBX morph animation exceeds the native sample budget.");
            }
            AnimationTrack destination;
            destination.index = data.source_node;
            destination.property = "weights";
            destination.components = static_cast<std::uint32_t>(data.shapes.size());
            for (auto const& [time, exact] : times) {
                destination.times.push_back(time);
                for (std::size_t channel = 0; channel < data.channels.size(); ++channel) {
                    auto const weight = channels[channel] && channels[channel]->keys.count
                                            ? ufbx_evaluate_baked_vec3(channels[channel]->keys, exact).x * .01
                                            : data.channels[channel]->weight;
                    auto const values = progressive_weights(*data.channels[channel], weight);
                    destination.values.insert(destination.values.end(), values.begin(), values.end());
                }
            }
            append(clip, std::move(destination));
        }
    }

    void bake(ufbx_anim const& animation, std::string clip_name, std::string key) {
        ufbx_bake_opts options{};
        options.temp_allocator.memory_limit = maximum_bytes;
        options.result_allocator.memory_limit = maximum_bytes;
        options.trim_start_time = true;
        options.resample_rate = std::max(60.0, scene.settings.frames_per_second);
        options.max_keyframe_segments = 65'536;
        options.step_handling = UFBX_BAKE_STEP_HANDLING_IDENTICAL_TIME;
        options.key_reduction_enabled = true;
        options.key_reduction_rotation = true;
        options.key_reduction_threshold = 1e-7;
        ufbx_error                                                        error{};
        std::unique_ptr<ufbx_baked_anim, decltype(&ufbx_free_baked_anim)> baked(ufbx_bake_anim(&scene, &animation, &options, &error),
                                                                                &ufbx_free_baked_anim);
        if (!baked)
            throw std::invalid_argument("Could not bake FBX animation: " + error_text(error));
        // ufbx's tick-exact trimming handles positive take starts. Negative
        // starts are legal too; shift those already evaluated key times here.
        if (animation.time_begin < 0) {
            for (auto& node : baked->nodes) {
                for (auto& key : node.translation_keys)
                    key.time -= animation.time_begin;
                for (auto& key : node.rotation_keys)
                    key.time -= animation.time_begin;
                for (auto& key : node.scale_keys)
                    key.time -= animation.time_begin;
            }
            for (auto& element : baked->elements)
                for (auto& property : element.props) {
                    for (auto& key : property.keys)
                        key.time -= animation.time_begin;
                }
        }
        AnimationClip clip;
        clip.name = std::move(clip_name);
        clip.key = std::move(key);
        // ufbx keeps playback/key-range metadata in source time even when its
        // actual baked keys are trimmed. Use the key arrays for native duration.
        double duration = std::max(0.0, baked->playback_duration);
        for (auto const& node : baked->nodes) {
            for (auto const& key : node.translation_keys)
                duration = std::max(duration, key.time);
            for (auto const& key : node.rotation_keys)
                duration = std::max(duration, key.time);
            for (auto const& key : node.scale_keys)
                duration = std::max(duration, key.time);
        }
        for (auto const& element : baked->elements)
            for (auto const& property : element.props) {
                for (auto const& key : property.keys)
                    duration = std::max(duration, key.time);
            }
        clip.duration_seconds = finite(duration);
        for (auto const& node : baked->nodes) {
            track(clip, node.typed_id, "translation", node.translation_keys, translation,
                  [&](double t) { return ufbx_evaluate_baked_vec3(node.translation_keys, t); });
            track(clip, node.typed_id, "rotation", node.rotation_keys, rotation,
                  [&](double t) { return ufbx_evaluate_baked_quat(node.rotation_keys, t); });
            track(clip, node.typed_id, "scale", node.scale_keys, scaling,
                  [&](double t) { return ufbx_evaluate_baked_vec3(node.scale_keys, t); });
        }
        morph_tracks(clip, *baked);
        for (auto const& element : baked->elements) {
            auto const* original = scene.elements.data[element.element_id];
            for (auto const& property : element.props) {
                auto const property_name = std::string_view(property.name.data, property.name.length);
                if (original->type == UFBX_ELEMENT_BLEND_CHANNEL && property_name == "DeformPercent")
                    continue;
                if (original->type == UFBX_ELEMENT_NODE && property_name == "Visibility" && property.keys.count) {
                    AnimationTrack visibility;
                    visibility.index = original->typed_id;
                    visibility.property = "visibility";
                    visibility.components = 1;
                    visibility.interpolation = AnimationInterpolation::Step;
                    for (auto const& key : property.keys) {
                        if (key.flags & (UFBX_BAKED_KEY_STEP_LEFT | UFBX_BAKED_KEY_STEP_RIGHT))
                            continue;
                        float const time = finite(key.time);
                        if (time < 0 || time > clip.duration_seconds)
                            continue;
                        if (!visibility.times.empty() && visibility.times.back() == time)
                            continue;
                        visibility.times.push_back(time);
                        visibility.values.push_back(key.value.x == 0 ? 0.F : 1.F);
                    }
                    if (!visibility.times.empty())
                        append(clip, std::move(visibility));
                } else {
                    diagnostic("FBX animated property '" + std::string(property_name) +
                               "' is not a native clip channel and retains its authored default value.");
                }
            }
        }
        result.animation->clips.push_back(std::move(clip));
    }

    void finish() {
        if (!result.animation)
            return;
        result.animation->camera_count = static_cast<std::uint32_t>(result.cameras.size());
        result.animation->light_count = static_cast<std::uint32_t>(result.lights.size());
        for (auto const& node : result.nodes) {
            if (!node.animation_node)
                continue;
            auto& destination = result.animation->nodes.at(*node.animation_node);
            if (node.camera)
                destination.camera = static_cast<std::uint32_t>(*node.camera);
            if (node.light) {
                destination.light = static_cast<std::uint32_t>(*node.light);
                destination.light_intensity = result.lights.at(*node.light).intensity;
            }
        }
        std::unordered_map<std::string, unsigned> counts;
        for (auto const* stack : scene.anim_stacks)
            ++counts[name(stack->name, "")];
        for (auto const* stack : scene.anim_stacks) {
            auto const clip_name = name(stack->name, "FBX Take " + std::to_string(stack->typed_id + 1));
            auto const key =
                counts[name(stack->name, "")] == 1 && stack->name.length ? "name:" + clip_name : "index:" + std::to_string(stack->typed_id);
            bake(*stack->anim, clip_name, key);
        }
        if (!scene.anim_stacks.count && scene.anim_curves.count && scene.anim)
            bake(*scene.anim, "FBX Animation", "default");
        validate_animation_set(*result.animation);
        if (!result.animation->clips.empty()) {
            diagnostic(
                "FBX animation stacks retain native clips; layered curves, pivots and Euler rotations are baked through ufbx at at least 60 Hz with source keys retained. Stepped boundaries use adjacent native float times.");
        }
    }
};

FbxAnimationImport::FbxAnimationImport(ModelSource& result, ufbx_scene const& scene, std::function<void(std::string)> diagnostic)
    : impl_(std::make_unique<Impl>(result, scene, std::move(diagnostic))) {}
FbxAnimationImport::~FbxAnimationImport() = default;
void FbxAnimationImport::bind_node(ModelNode& destination, ufbx_node const& source) {
    if (impl_->result.animation)
        destination.animation_node = source.typed_id;
}
void FbxAnimationImport::bind_mesh(ModelNode& destination, ufbx_node const& source, bool geometry_child) {
    impl_->bind_mesh(destination, source, geometry_child);
}
void FbxAnimationImport::deformers(MeshAsset& destination, ufbx_node const& source, std::span<std::uint32_t const> control_points) {
    impl_->deformers(destination, source, control_points);
}
void FbxAnimationImport::finish() { impl_->finish(); }
} // namespace tajs::assets
