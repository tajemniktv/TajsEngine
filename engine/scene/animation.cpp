#include "engine/core/diagnostics/diagnostics.h"
#include "engine/scene/animation.h"
#include "engine/core/tasks.h"

#include "engine/assets/material_animation.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
using namespace DirectX;
using assets::AnimationTarget;

XMMATRIX matrix(TransformComponent const& transform) {
    auto value = XMLoadFloat4x4(&transform.local_basis);
    value.r[3] = XMVectorSetW(XMLoadFloat3(&transform.position), 1);
    return value;
}

TransformComponent transform_component(FXMMATRIX value) {
    TransformComponent result;
    XMStoreFloat3(&result.position, value.r[3]);
    auto basis = value;
    basis.r[3] = XMVectorSet(0, 0, 0, 1);
    XMStoreFloat4x4(&result.local_basis, basis);
    return result;
}

bool same_matrices(std::span<XMFLOAT4X4 const> a, std::span<XMFLOAT4X4 const> b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size_bytes()) == 0);
}

void apply_camera(CameraComponent& camera, std::string_view property, std::span<float const> value) {
    if (value.size() != 1U) {
        throw std::invalid_argument("Camera animation properties are scalar.");
    }
    if (property == "perspective/yfov") {
        camera.vertical_fov_degrees = XMConvertToDegrees(value[0]);
    } else if (property == "perspective/aspectRatio") {
        camera.aspect_ratio = value[0];
    } else if (property == "perspective/znear" || property == "orthographic/znear") {
        camera.near_distance_m = value[0];
    } else if (property == "perspective/zfar" || property == "orthographic/zfar") {
        camera.far_distance_m = value[0];
    } else if (property == "orthographic/xmag") {
        camera.orthographic_width_m = 2 * value[0];
    } else if (property == "orthographic/ymag") {
        camera.orthographic_height_m = 2 * value[0];
    } else {
        throw std::invalid_argument("Unsupported camera animation property: " + std::string(property));
    }
}

struct AnimatedLight {
    LightComponent component;
    float          raw_intensity = 0;
};

void apply_light(AnimatedLight& light, std::string_view property, std::span<float const> value) {
    auto& target = light.component.properties;
    if (property == "color" && value.size() == 3U) {
        target.color = {value[0], value[1], value[2]};
    } else if (value.size() == 1U) {
        if (property == "color/0") {
            target.color.x = value[0];
        } else if (property == "color/1") {
            target.color.y = value[0];
        } else if (property == "color/2") {
            target.color.z = value[0];
        } else if (property == "intensity") {
            light.raw_intensity = value[0];
        } else if (property == "range") {
            target.range = value[0];
        } else if (property == "spot/innerConeAngle") {
            target.inner_degrees = XMConvertToDegrees(value[0]);
        } else if (property == "spot/outerConeAngle") {
            target.outer_degrees = XMConvertToDegrees(value[0]);
        } else {
            throw std::invalid_argument("Unsupported light animation property: " + std::string(property));
        }
    } else {
        throw std::invalid_argument("A light animation property has the wrong value shape.");
    }
}
} // namespace

struct AnimationSystem::Impl {
    Playback playback = Playback::Authored;
    struct NodePose {
        XMFLOAT3            translation, scale;
        XMFLOAT4            rotation;
        XMFLOAT4X4          local;
        std::vector<float>  weights;
        bool                animated_transform = false;
        std::optional<bool> visible;
    };
    struct Fade {
        std::uint32_t         clip;
        double                time, duration;
        double                elapsed = 0;
        std::vector<NodePose> nodes{};
        [[nodiscard]] float weight() const { return static_cast<float>(elapsed / duration); }
    };
    struct Player {
        AnimationPlayerComponent                                                          authored;
        std::shared_ptr<assets::AnimationSetAsset const>                                  source;
        std::uint32_t                                                                     clip = 0;
        double                                                                            time = 0;
        bool                                                                              playing = false;
        std::uint64_t                                                                     history_epoch = 0;
        std::vector<NodePose>                                                             nodes;
        std::vector<EntityId>                                                             entities;
        std::vector<XMFLOAT4X4>                                                           world;
        std::unordered_map<assets::AssetId, assets::SurfaceMaterial, assets::AssetIdHash> materials;
        bool                                                                              world_ready = false;
        std::optional<Fade>                                                               fade{};
    };
    struct Binding {
        EntityId               player = 0;
        AnimationNodeComponent node;
    };
    struct MeshPose {
        std::shared_ptr<assets::MeshAsset const> source, posed;
        std::vector<float>                       weights;
        std::vector<XMFLOAT4X4>                  palette;
        std::uint64_t                            history_epoch = 0;
        bool                                     world_space = false;
        XMFLOAT4X4                               output_transform{};
    };
    std::unordered_map<EntityId, Player>                players;
    std::unordered_map<EntityId, EntityId>              owners;
    std::unordered_map<EntityId, Binding>               bindings;
    std::unordered_map<EntityId, std::vector<MeshPose>> meshes;

    static double duration(Player const& player) {
        return player.source->clips.empty() ? 0 : player.source->clips.at(player.clip).duration_seconds;
    }

    static void clamp_time(Player& player) {
        double const end = duration(player);
        player.time = std::clamp(player.time, 0.0, end);
        if (end == 0 && !player.fade) {
            player.playing = false;
        }
    }

    std::weak_ptr<AnimationLayout const> bound_layout;

    void sync_players(EntityWorld const& graph, assets::AssetDatabase const& database,
                      std::shared_ptr<AnimationLayout const> const& layout) {
        bool reuse = layout && layout == bound_layout.lock();
        bound_layout.reset();
        std::unordered_set<EntityId> seen;
        graph.each<AnimationPlayerComponent>([&](EntityId entity, AnimationPlayerComponent const& authored) {
            auto const* record = database.find(authored.source);
            auto const* source = record ? record->get<assets::AnimationSetAsset>() : nullptr;
            if (!source || (!source->clips.empty() && authored.clip >= source->clips.size()) ||
                (source->clips.empty() && authored.clip != 0U)) {
                throw std::invalid_argument("An animation player references a missing source or clip.");
            }
            seen.insert(entity);
            auto [entry, fresh] = players.try_emplace(entity);
            auto&       player = entry->second;
            bool const  source_changed = fresh || player.source.get() != source;
            bool const  authored_reset = fresh || authored.source != player.authored.source || authored.clip != player.authored.clip ||
                                         authored.time_seconds != player.authored.time_seconds;
            std::string selected_key;
            if (source_changed && !fresh && player.clip < player.source->clips.size()) {
                selected_key = player.source->clips[player.clip].key;
            }
            if (source_changed) {
                reuse = false;
                assets::validate_animation_set(*source);
                player.source = {record->payload_data(), source};
                player.nodes.resize(source->nodes.size());
                player.entities.resize(source->nodes.size());
                player.world.resize(source->nodes.size());
            }
            if (source_changed || authored_reset) {
                player.fade.reset();
                ++player.history_epoch;
            }
            if (authored_reset) {
                player.clip = authored.clip;
                player.time = authored.time_seconds;
            } else if (source_changed) {
                // Reimport is a new pose source, but it should not restart a
                // paused preview. Keep the selected source clip by stable key.
                auto const matching = std::ranges::find(source->clips, selected_key, &assets::AnimationClip::key);
                player.clip =
                    matching == source->clips.end() ? authored.clip : static_cast<std::uint32_t>(matching - source->clips.begin());
            }
            if (fresh || authored.source != player.authored.source || authored.playing != player.authored.playing) {
                player.playing = playback == Playback::Authored && authored.playing;
            }
            player.authored = authored;
            clamp_time(player);
            player.world_ready = false;
            player.materials.clear();

            for (std::size_t index = 0; index < source->nodes.size(); ++index) {
                auto const& rest = source->nodes[index];
                auto&       pose = player.nodes[index];
                pose.translation = rest.translation;
                pose.rotation = rest.rotation;
                pose.scale = rest.scale;
                pose.local = rest.local_transform;
                pose.weights = rest.morph_weights;
                pose.animated_transform = false;
                pose.visible.reset();
            }
        });
        std::erase_if(players, [&](auto const& pair) { return !seen.contains(pair.first); });
        if (reuse) {
            bound_layout = layout;
            return;
        }
        for (auto& entry : players)
            std::ranges::fill(entry.second.entities, 0U);
        owners.clear();
        bindings.clear();
        std::vector<EntityId> chain;
        for (auto const entity : graph.entities()) {
            auto cursor = entity;
            while (cursor != 0 && !owners.contains(cursor) && !players.contains(cursor)) {
                chain.push_back(cursor);
                cursor = graph.get<ParentComponent>(cursor).entity;
                if (chain.size() > graph.size()) {
                    throw std::invalid_argument("An animation hierarchy contains a cycle.");
                }
            }
            auto const owner = cursor == 0 ? 0 : players.contains(cursor) ? cursor : owners.at(cursor);
            if (cursor != 0 && players.contains(cursor)) {
                owners[cursor] = cursor;
            }
            for (auto const member : chain) {
                owners[member] = owner;
            }
            chain.clear();
        }
        graph.each<AnimationNodeComponent>([&](EntityId entity, AnimationNodeComponent const& node) {
            auto const owner = owners.at(entity);
            if (owner == 0) {
                throw std::invalid_argument("An animation node needs an ancestor Animation Player.");
            }
            auto& player = players.at(owner);
            if (node.index >= player.nodes.size()) {
                throw std::invalid_argument("An animation node index is outside its source hierarchy.");
            }
            bindings.emplace(entity, Binding{owner, node});
            if (node.apply_transform) {
                auto& bound = player.entities[node.index];
                if (bound != 0) {
                    throw std::invalid_argument("A player has duplicate transform bindings for one source node.");
                }
                bound = entity;
            }
            if (node.morph_weights && node.morph_weights->size() != player.nodes[node.index].weights.size()) {
                throw std::invalid_argument("Authored morph weights must match the source node's target count.");
            }
        });
        bound_layout = layout;
        std::erase_if(meshes, [&](auto const& pair) { return !graph.contains(pair.first); });
    }

    static void blend_pose(NodePose const& from, NodePose& to, float weight) {
        if (from.animated_transform || to.animated_transform) {
            XMStoreFloat3(&to.translation, XMVectorLerp(XMLoadFloat3(&from.translation), XMLoadFloat3(&to.translation), weight));
            XMStoreFloat3(&to.scale, XMVectorLerp(XMLoadFloat3(&from.scale), XMLoadFloat3(&to.scale), weight));
            XMStoreFloat4(&to.rotation, XMQuaternionSlerp(XMQuaternionNormalize(XMLoadFloat4(&from.rotation)),
                                                          XMQuaternionNormalize(XMLoadFloat4(&to.rotation)), weight));
            to.animated_transform = true;
        }
        for (std::size_t i = 0; i < to.weights.size(); ++i) {
            to.weights[i] = std::lerp(from.weights[i], to.weights[i], weight);
        }
        if (weight < .5F) {
            to.visible = from.visible;
        }
    }

    struct Evaluation {
        Player*                                       player;
        std::unordered_map<EntityId, CameraComponent> cameras{};
        std::unordered_map<EntityId, AnimatedLight>   lights{};
    };

    static void sample_player(Evaluation& job, EntityWorld const& graph, assets::AssetDatabase const& database) {
        auto&              player = *job.player;
        auto&              cameras = job.cameras;
        auto&              lights = job.lights;
        std::vector<float> sampled;
        auto const         sample_clip = [&](std::uint32_t index_to_sample, double time, std::vector<NodePose>& nodes, bool dominant) {
            auto const& clip = player.source->clips.at(index_to_sample);
            for (auto const& track : clip.tracks) {
                // Property pointers can be discrete or constrained as a group
                // (e.g. camera planes). Switch those with the dominant clip.
                if (!dominant && track.target != AnimationTarget::Node) {
                    continue;
                }
                sampled.resize(track.components);
                assets::sample_animation_track(track, static_cast<float>(time), sampled);
                if (track.target == AnimationTarget::Node) {
                    auto& node = nodes.at(track.index);
                    if (track.property == "translation") {
                        node.translation = {sampled[0], sampled[1], sampled[2]};
                        node.animated_transform = true;
                    } else if (track.property == "rotation") {
                        node.rotation = {sampled[0], sampled[1], sampled[2], sampled[3]};
                        node.animated_transform = true;
                    } else if (track.property == "scale") {
                        node.scale = {sampled[0], sampled[1], sampled[2]};
                        node.animated_transform = true;
                    } else if (track.property == "weights") {
                        node.weights = sampled;
                    } else if (track.property == "visibility") {
                        node.visible = sampled[0] != 0;
                    } else {
                        throw std::invalid_argument("Unsupported node animation property: " + track.property);
                    }
                } else if (track.target == AnimationTarget::Material) {
                    auto const id = player.source->materials.at(track.index);
                    if (id) {
                        auto [entry, fresh] = player.materials.try_emplace(id);
                        if (fresh) {
                            entry->second = database.resolve_material(id);
                        }
                        assets::apply_gltf_material_property(entry->second, track.property, sampled);
                    }
                } else {
                    for (std::size_t index = 0; index < player.nodes.size(); ++index) {
                        auto const entity = player.entities[index];
                        if (entity == 0) {
                            continue;
                        }
                        auto const& source_node = player.source->nodes[index];
                        if (track.target == AnimationTarget::Camera && source_node.camera == track.index) {
                            if (auto const* camera = graph.try_get<CameraComponent>(entity)) {
                                auto [entry, fresh] = cameras.try_emplace(entity, *camera);
                                static_cast<void>(fresh);
                                apply_camera(entry->second, track.property, sampled);
                            }
                        } else if (track.target == AnimationTarget::Light && source_node.light == track.index) {
                            if (auto const* light = graph.try_get<LightComponent>(entity)) {
                                auto [entry, fresh] = lights.try_emplace(entity);
                                if (fresh) {
                                    entry->second.component = *light;
                                    float const luminance = rec709_luminance(light->properties.color);
                                    entry->second.raw_intensity =
                                        luminance > 0 ? light->properties.intensity / luminance : source_node.light_intensity;
                                }
                                apply_light(entry->second, track.property, sampled);
                            }
                        }
                    }
                }
            }
        };
        if (player.fade) {
            // Both clips start at rest so unmatched channels fade to or from
            // the source rig's defaults instead of the previous frame.
            auto& fade = *player.fade;
            fade.nodes = player.nodes;
            auto const weight = fade.weight();
            sample_clip(fade.clip, fade.time, fade.nodes, weight < .5F);
            sample_clip(player.clip, player.time, player.nodes, weight >= .5F);
            for (std::size_t i = 0; i < player.nodes.size(); ++i) {
                blend_pose(fade.nodes[i], player.nodes[i], weight);
            }
        } else if (!player.source->clips.empty()) {
            sample_clip(player.clip, player.time, player.nodes, true);
        }
        for (std::size_t index = 0; index < player.nodes.size(); ++index) {
            auto&      pose = player.nodes[index];
            auto       local = pose.animated_transform ? XMMatrixAffineTransformation(XMLoadFloat3(&pose.scale), XMVectorZero(),
                                                                                      XMQuaternionNormalize(XMLoadFloat4(&pose.rotation)),
                                                                                      XMLoadFloat3(&pose.translation))
                                                       : XMLoadFloat4x4(&pose.local);
            auto const entity = player.entities[index];
            if (entity != 0) {
                auto const authored = matrix(graph.get<TransformComponent>(entity));
                if (pose.animated_transform) {
                    auto const rest = XMLoadFloat4x4(&player.source->nodes[index].local_transform);
                    if (XMVectorGetX(XMMatrixDeterminant(rest)) == 0) {
                        throw std::invalid_argument("An animated transform's rest matrix must be invertible.");
                    }
                    // Keep authored instance/source edits as a local offset from
                    // the imported rest pose; animation never overwrites the asset.
                    local = local * XMMatrixInverse(nullptr, rest) * authored;
                } else {
                    local = authored;
                }
            }
            XMStoreFloat4x4(&pose.local, local);
        }
    }

    void evaluate(EntityWorld& graph, assets::AssetDatabase const& database, std::shared_ptr<AnimationLayout const> const& layout) {
        sync_players(graph, database, layout);
        std::vector<Evaluation> jobs;
        jobs.reserve(players.size());
        for (auto& entry : players)
            jobs.push_back({&entry.second});

        // Sampling reads only the bind pose. Commit after joining, on the ECS owner thread.
        if (jobs.size() >= 4) {
            std::atomic_size_t next{};
            core::parallel_invoke(static_cast<unsigned>(jobs.size()),
                                  [&] { sample_player(jobs[next.fetch_add(1, std::memory_order_relaxed)], graph, database); });
        } else {
            for (auto& job : jobs)
                sample_player(job, graph, database);
        }
        for (auto& job : jobs) {
            auto const& player = *job.player;
            for (std::size_t index = 0; index < player.nodes.size(); ++index) {
                auto const entity = player.entities[index];
                if (!entity)
                    continue;
                auto const& pose = player.nodes[index];
                if (pose.animated_transform)
                    graph.set<TransformComponent>(entity, transform_component(XMLoadFloat4x4(&pose.local)));
                if (pose.visible)
                    graph.set<VisibilityComponent>(entity, {*pose.visible});
            }
            for (auto const& [entity, camera] : job.cameras) {
                validate_camera_clip(camera);
                graph.set<CameraComponent>(entity, camera);
            }
            for (auto& [entity, light] : job.lights) {
                light.component.properties.intensity = light.raw_intensity * rec709_luminance(light.component.properties.color);
                validate_light(light.component.kind, light.component.properties);
                graph.set<LightComponent>(entity, light.component);
            }
        }
    }

    void evaluate_world(EntityId root, Player& player, EntityTransforms const& transforms) {
        if (player.world_ready) {
            return;
        }
        auto const                 root_world = transforms.world(transforms.index(root).value());
        std::vector<std::uint8_t>  ready(player.nodes.size());
        std::vector<std::uint32_t> chain;
        for (std::uint32_t index = 0; index < player.nodes.size(); ++index) {
            std::optional<std::uint32_t> cursor = index;
            while (cursor && ready[*cursor] == 0U) {
                ready[*cursor] = 1U;
                chain.push_back(*cursor);
                // A bound node already has its complete ECS ancestry. Missing
                // skeleton nodes follow the complete source hierarchy instead.
                cursor = player.entities[*cursor] ? std::nullopt : player.source->nodes[*cursor].parent;
            }
            if (cursor && ready[*cursor] == 1U) {
                throw std::invalid_argument("An animation hierarchy contains a cycle.");
            }
            while (!chain.empty()) {
                auto const node = chain.back();
                chain.pop_back();
                XMMATRIX world;
                if (auto const entity = player.entities[node]; entity != 0) {
                    world = transforms.world(transforms.index(entity).value());
                } else {
                    auto const parent = player.source->nodes[node].parent;
                    world = XMLoadFloat4x4(&player.nodes[node].local) * (parent ? XMLoadFloat4x4(&player.world[*parent]) : root_world);
                }
                XMStoreFloat4x4(&player.world[node], world);
                ready[node] = 2U;
            }
        }
        player.world_ready = true;
    }
};

AnimationSystem::AnimationSystem(Playback playback) : impl_(std::make_unique<Impl>()) { impl_->playback = playback; }
AnimationSystem::~AnimationSystem() = default;
AnimationSystem::AnimationSystem(AnimationSystem&&) noexcept = default;
AnimationSystem& AnimationSystem::operator=(AnimationSystem&&) noexcept = default;

void AnimationSystem::evaluate(EntityWorld& graph, assets::AssetDatabase const& database,
                               std::shared_ptr<AnimationLayout const> const& layout) {
    TAJS_PROFILE_SCOPE_CATEGORY("Scene.Animation.Evaluate", tajs::diagnostics::Category::Scene);
    impl_->evaluate(graph, database, layout);
}

bool AnimationSystem::player_owned(EntityId entity) const {
    auto const found = impl_->owners.find(entity);
    return found != impl_->owners.end() && found->second != 0;
}

bool AnimationSystem::advance(float seconds) {
    TAJS_PROFILE_SCOPE_CATEGORY("Scene.Animation.Advance", tajs::diagnostics::Category::Scene);
    if (!std::isfinite(seconds) || seconds < 0) {
        throw std::invalid_argument("Animation elapsed time must be finite and nonnegative.");
    }
    bool changed = false;
    for (auto& [id, player] : impl_->players) {
        static_cast<void>(id);
        if (!player.playing || seconds == 0 || (!player.fade && player.authored.speed == 0)) {
            continue;
        }
        auto const advance_clock = [&](double& time, double end) {
            double const delta = static_cast<double>(seconds) * player.authored.speed;
            time += delta;
            if (player.authored.loop && end > 0) {
                if (time >= end || time < 0) {
                    ++player.history_epoch;
                    time = std::fmod(time, end);
                    if (time < 0) {
                        time += end;
                    }
                }
                return false;
            }
            time = std::clamp(time, 0.0, end);
            return end == 0 || (delta > 0 && time == end) || (delta < 0 && time == 0);
        };
        if (player.fade) {
            auto& fade = *player.fade;
            fade.elapsed += seconds;
            if (fade.elapsed >= fade.duration) {
                player.fade.reset();
            } else {
                advance_clock(fade.time, player.source->clips.at(fade.clip).duration_seconds);
            }
            changed = true;
        }
        double const previous = player.time;
        if (advance_clock(player.time, Impl::duration(player)) && !player.fade) {
            player.playing = false;
        }
        changed |= player.time != previous;
    }
    return changed;
}

bool AnimationSystem::playing() const {
    return std::ranges::any_of(impl_->players, [](auto const& entry) {
        return entry.second.playing && (entry.second.fade || (entry.second.authored.speed != 0 && Impl::duration(entry.second) > 0));
    });
}

std::vector<AnimationPlayback> AnimationSystem::playback() const {
    std::vector<AnimationPlayback> result;
    result.reserve(impl_->players.size());
    for (auto const& [entity, player] : impl_->players) {
        result.push_back({entity, player.authored.source, player.clip, player.time, static_cast<float>(Impl::duration(player)),
                          player.playing, player.authored.loop, player.source->clips.size()});
        if (auto const& fade = player.fade) {
            result.back().transition = AnimationTransition{fade->clip, static_cast<float>(fade->duration), fade->time, fade->elapsed};
        }
    }
    std::ranges::sort(result, {}, &AnimationPlayback::entity);
    return result;
}

void AnimationSystem::play(EntityId player, bool value) {
    auto& state = impl_->players.at(player);
    if (value && !state.playing && !state.fade) {
        if (state.authored.speed >= 0 && state.time >= Impl::duration(state)) {
            state.time = 0;
            ++state.history_epoch;
        } else if (state.authored.speed < 0 && state.time <= 0) {
            state.time = Impl::duration(state);
            ++state.history_epoch;
        }
    }
    state.playing = value;
    Impl::clamp_time(state);
}

void AnimationSystem::seek(EntityId player, float seconds) {
    if (!std::isfinite(seconds) || seconds < 0) {
        throw std::invalid_argument("Animation time must be finite and nonnegative.");
    }
    auto& state = impl_->players.at(player);
    if (state.fade || state.time != std::clamp(static_cast<double>(seconds), 0.0, Impl::duration(state))) {
        ++state.history_epoch;
    }
    state.fade.reset();
    state.time = seconds;
    Impl::clamp_time(state);
}

void AnimationSystem::select_clip(EntityId player, std::uint32_t clip) {
    auto& state = impl_->players.at(player);
    if (clip >= state.source->clips.size()) {
        throw std::out_of_range("Animation clip is outside the source set.");
    }
    ++state.history_epoch;
    state.fade.reset();
    state.clip = clip;
    state.time = state.authored.speed < 0 ? Impl::duration(state) : 0;
    Impl::clamp_time(state);
}

void AnimationSystem::transition(EntityId player, std::uint32_t clip, float duration_seconds) {
    if (!std::isfinite(duration_seconds) || duration_seconds < 0) {
        throw std::invalid_argument("Animation transition duration must be finite and nonnegative.");
    }
    auto& state = impl_->players.at(player);
    if (clip >= state.source->clips.size()) {
        throw std::out_of_range("Animation clip is outside the source set.");
    }
    if (duration_seconds == 0) {
        select_clip(player, clip);
        play(player, true);
        return;
    }
    if (state.fade) {
        throw std::logic_error("An animation transition is already in progress.");
    }
    state.fade = Impl::Fade{state.clip, state.time, duration_seconds};
    state.clip = clip;
    state.time = state.authored.speed < 0 ? Impl::duration(state) : 0;
    state.playing = true;
}

void AnimationSystem::restore_clock(EntityId player, std::uint32_t clip, double seconds, bool playing,
                                    std::optional<AnimationTransition> const& transition) {
    auto&       state = impl_->players.at(player);
    auto const& clips = state.source->clips;
    auto const  valid_time = [&](std::uint32_t index, double time) {
        return index < clips.size() && time >= 0 && time <= clips[index].duration_seconds;
    };
    if (!valid_time(clip, seconds) ||
        (transition && (!valid_time(transition->from_clip, transition->from_time_seconds) || !std::isfinite(transition->duration_seconds) ||
                        !(transition->elapsed_seconds >= 0 && transition->elapsed_seconds < transition->duration_seconds)))) {
        throw std::invalid_argument("Saved animation clock is outside the clip or transition.");
    }
    state.fade.reset();
    if (transition) {
        state.fade =
            Impl::Fade{transition->from_clip, transition->from_time_seconds, transition->duration_seconds, transition->elapsed_seconds};
    }
    state.clip = clip;
    state.time = seconds;
    state.playing = playing;
    ++state.history_epoch;
    Impl::clamp_time(state);
}

void AnimationSystem::reset() { *this = AnimationSystem(impl_->playback); }

std::shared_ptr<assets::MeshAsset const> AnimationSystem::mesh(EntityId entity, unsigned primitive,
                                                               std::shared_ptr<assets::MeshAsset const> const& source,
                                                               EntityTransforms const& transforms, bool const world_space) {
    if (!source || (!world_space && source->skin_vertices.empty() && source->morph_targets.empty())) {
        return source;
    }
    auto const found = impl_->bindings.find(entity);
    if (found == impl_->bindings.end() && !world_space) {
        // A standalone mesh preview has no rig placement. Morph defaults are
        // zero and skinning uses the stored bind geometry until a player exists.
        return source;
    }
    auto const*              binding = found == impl_->bindings.end() ? nullptr : &found->second;
    auto const               owner = impl_->owners.find(entity);
    auto const               player_id = binding ? binding->player : owner == impl_->owners.end() ? 0 : owner->second;
    auto*                    player = player_id == 0 ? nullptr : &impl_->players.at(player_id);
    auto const*              node = binding ? &player->nodes.at(binding->node.index) : nullptr;
    auto const*              rest = binding ? &player->source->nodes.at(binding->node.index) : nullptr;
    std::vector<float> const default_weights(source->morph_targets.size());
    auto const& weights = binding ? (binding->node.morph_weights ? *binding->node.morph_weights : node->weights) : default_weights;
    auto const  history_epoch = player ? player->history_epoch : 0;
    XMFLOAT4X4  output_transform{};
    if (world_space) {
        XMStoreFloat4x4(&output_transform, transforms.world(transforms.index(entity).value()));
    }
    std::vector<XMFLOAT4X4> palette;
    if (!source->skin_vertices.empty() && rest && rest->skin) {
        impl_->evaluate_world(binding->player, *player, transforms);
        auto const& skin = player->source->skins.at(*rest->skin);
        // A singular mesh placement has no local inverse. The glTF skin result
        // is nevertheless well-defined directly in world space through joints.
        auto const inverse =
            world_space ? XMMatrixIdentity() : XMMatrixInverse(nullptr, transforms.world(transforms.index(entity).value()));
        palette.resize(skin.joints.size());
        for (std::size_t joint = 0; joint < skin.joints.size(); ++joint) {
            XMStoreFloat4x4(&palette[joint], XMLoadFloat4x4(&skin.inverse_bind_matrices[joint]) *
                                                 XMLoadFloat4x4(&player->world[skin.joints[joint]]) * inverse);
        }
    }
    auto& sections = impl_->meshes[entity];
    if (sections.size() <= primitive) {
        sections.resize(static_cast<std::size_t>(primitive) + 1U);
    }
    auto&      cached = sections[primitive];
    bool const same_space = cached.world_space == world_space;
    bool const same_output =
        !world_space || !palette.empty() || std::memcmp(&cached.output_transform, &output_transform, sizeof(output_transform)) == 0;
    if (cached.source == source && cached.posed && cached.history_epoch == history_epoch && same_space && same_output &&
        cached.weights == weights && same_matrices(cached.palette, palette)) {
        return cached.posed;
    }
    auto const previous = cached.source == source && cached.history_epoch == history_epoch && same_space ? cached.posed : nullptr;
    auto       posed = std::make_shared<assets::MeshAsset>(
        assets::deform_mesh(*source, weights, palette, previous.get(), world_space && palette.empty() ? &output_transform : nullptr));
    if (!world_space || !palette.empty())
        assets::record_morph_pose(posed, source, weights, palette);
    if (posed->previous_pose_valid) {
        posed->previous_pose_source = previous;
    }
    cached.source = source;
    cached.posed = std::move(posed);
    cached.weights = weights;
    cached.palette = std::move(palette);
    cached.history_epoch = history_epoch;
    cached.world_space = world_space;
    cached.output_transform = output_transform;
    return cached.posed;
}

assets::SurfaceMaterial const& AnimationSystem::material(EntityId entity, assets::AssetId id,
                                                         assets::SurfaceMaterial const& authored) const {
    auto const found = impl_->owners.find(entity);
    if (found == impl_->owners.end() || found->second == 0) {
        return authored;
    }
    auto const& materials = impl_->players.at(found->second).materials;
    auto const  material = materials.find(id);
    return material == materials.end() ? authored : material->second;
}
} // namespace tajs::scene
