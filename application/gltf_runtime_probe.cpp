#include "application/commands.h"
#include "engine/assets/material_edit.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/project/native_project.h"
#include "engine/scene/animation.h"
#include "engine/scene/composition.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/render_world.h"
#include "engine/scene/material_variants.h"
#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <set>
#include <span>
#include <type_traits>
#include <unordered_set>

namespace {
using namespace tajs;
using Json = nlohmann::json;
using namespace DirectX;

struct Fingerprint {
    std::uint64_t value = 14695981039346656037ULL;
    void bytes(std::span<std::byte const> input) {
        for (auto byte : input) {
            value = (value ^ std::to_integer<unsigned char>(byte)) * 1099511628211ULL;
        }
    }
    template <class T> void append(T const& input) { bytes(std::as_bytes(std::span(&input, 1U))); }
    std::string text() const { return std::format("{:016x}", value); }
};

void require(bool value, std::string_view message) {
    if (!value) {
        throw std::runtime_error(std::string(message));
    }
}
void finite(float value) { require(std::isfinite(value), "A runtime pose contains a nonfinite value."); }
void finite(XMFLOAT3 value) {
    finite(value.x);
    finite(value.y);
    finite(value.z);
}
void finite(XMFLOAT4 value) {
    finite(value.x);
    finite(value.y);
    finite(value.z);
    finite(value.w);
}

Json summarize(scene::RenderWorldSnapshot const& world) {
    Fingerprint                                    geometry, materials, lighting;
    std::uint64_t                                  vertices = 0, indices = 0, deformed = 0;
    std::set<std::pair<scene::EntityId, unsigned>> identities;
    std::unordered_set<assets::MeshAsset const*>   checked;
    for (auto const& section : world.sections) {
        require(section.mesh && identities.emplace(section.id, section.primitive).second,
                "The runtime world contains an invalid or duplicate primitive identity.");
        finite(section.bounds.min);
        finite(section.bounds.max);
        for (auto const& row : section.transform.m) {
            for (float component : row) {
                finite(component);
            }
        }
        geometry.append(section.id);
        geometry.append(section.primitive);
        geometry.append(section.transform);
        vertices += section.mesh->vertices.size();
        indices += section.mesh->indices.size();
        deformed += section.mesh->deformation_active ? 1U : 0U;
        if (checked.insert(section.mesh.get()).second) {
            for (auto const& vertex : section.mesh->vertices) {
                finite(vertex.position);
                finite(vertex.normal);
                finite(vertex.tangent);
                finite(vertex.color);
                geometry.append(vertex.position);
                geometry.append(vertex.normal);
                geometry.append(vertex.color);
            }
            for (auto index : section.mesh->indices) {
                require(index < section.mesh->vertices.size(), "An evaluated primitive index is outside its vertex stream.");
                geometry.append(index);
            }
        }
        for (unsigned index = 0; index < assets::material_property_count; ++index) {
            auto const property = static_cast<assets::MaterialProperty>(index);
            if (assets::material_property_metadata(property).kind == assets::MaterialPropertyKind::Texture) {
                auto const& binding = assets::material_texture(section.material, property);
                finite(binding.transform.offset[0]);
                finite(binding.transform.offset[1]);
                finite(binding.transform.scale[0]);
                finite(binding.transform.scale[1]);
                finite(binding.transform.rotation);
                materials.append(binding.texcoord);
                materials.append(binding.address_u);
                materials.append(binding.address_v);
                materials.append(binding.transform);
            } else {
                auto const value = assets::material_property_value(section.material, property);
                std::visit(
                    [&](auto const& component) {
                        if constexpr (!std::is_same_v<std::remove_cvref_t<decltype(component)>, bool>) {
                            finite(component);
                        }
                        materials.append(component);
                    },
                    value);
            }
        }
    }
    for (auto const& light : world.local_lights) {
        finite(light.position);
        finite(light.properties.direction);
        finite(light.properties.color);
        finite(light.properties.intensity);
        lighting.append(light.entity);
        lighting.append(light.kind);
        lighting.append(light.position);
        lighting.append(light.properties.color);
        lighting.append(light.properties.intensity);
        lighting.append(light.properties.range);
        lighting.append(light.properties.direction);
    }
    finite(world.bounds.min);
    finite(world.bounds.max);
    return {{"sections", world.sections.size()},
            {"vertices", vertices},
            {"indices", indices},
            {"deformed_sections", deformed},
            {"local_lights", world.local_lights.size()},
            {"geometry_fingerprint", geometry.text()},
            {"material_fingerprint", materials.text()},
            {"light_fingerprint", lighting.text()}};
}

void unchanged_meshes(scene::RenderWorldSnapshot const& first, scene::RenderWorldSnapshot const& next) {
    require(first.sections.size() == next.sections.size(), "Repeating a paused pose changed visibility.");
    for (std::size_t index = 0; index < first.sections.size(); ++index) {
        auto const& a = first.sections[index];
        auto const& b = next.sections[index];
        require(a.id == b.id && a.primitive == b.primitive && a.mesh == b.mesh,
                "Repeating a paused pose allocated new geometry or reordered primitive identities.");
    }
}

Json inspect_optics(scene::EntityWorld const& authored, assets::AssetDatabase const& database, scene::AnimationSystem& animation) {
    auto evaluated = authored;
    animation.evaluate(evaluated, database);
    auto const  transforms = scene::validate_graph(evaluated, scene::TransformValidation::FiniteAffine);
    unsigned    camera_count = 0;
    Fingerprint optics;
    evaluated.each<scene::CameraComponent>([&](scene::EntityId entity, scene::CameraComponent const&) {
        auto const camera = scene::evaluate_entity_camera(evaluated, entity, transforms);
        auto const view = camera.view(), projection = camera.projection(16.F / 9.F);
        require(!XMMatrixIsNaN(view) && !XMMatrixIsInfinite(view) && !XMMatrixIsNaN(projection) && !XMMatrixIsInfinite(projection),
                "An animated camera produces a nonfinite view/projection.");
        optics.append(entity);
        optics.append(camera.position);
        optics.append(camera.vertical_fov_degrees);
        optics.append(camera.aspect_ratio);
        optics.append(camera.near_distance_m);
        optics.append(camera.far_distance_m);
        optics.append(camera.orthographic_width_m);
        optics.append(camera.orthographic_height_m);
        ++camera_count;
    });
    static_cast<void>(transforms);
    return {{"camera_instances", camera_count}, {"camera_fingerprint", optics.text()}};
}

Json run(std::filesystem::path const& project_path, assets::AssetId composition_id) {
    scene::NativeProject project(project_path);
    auto                 database = project.asset_store().load_catalog();
    auto const*          record = database.find(composition_id);
    auto const*          composition = record ? record->get<assets::CompositionAsset>() : nullptr;
    require(composition != nullptr, "The probe needs a saved native Composition asset.");
    auto graph = scene::resolve_compositions(composition->graph, database).graph;
    scene::validate_authored_graph(graph, database);
    auto const             before = scene::encode_native_graph(graph);
    scene::AnimationSystem animation;
    auto                   initial = scene::extract_render_world(graph, database, &animation);
    unchanged_meshes(initial, scene::extract_render_world(graph, database, &animation));
    Json report{
        {"schema_version", 1},
        {"status", "passed"},
        {"composition", assets::asset_id_string(composition_id)},
        {"scope",
         "CPU native asset reopen, finite poses, camera projections, immutable paused geometry and unchanged authored graph; GPU appearance is not verified"},
        {"initial", summarize(initial)},
        {"players", Json::array()},
        {"poses", Json::array()},
        {"material_variants", Json::array()}};
    std::uint64_t skins = 0, clips = 0, tracks = 0, morph_primitives = 0, skinned_primitives = 0;
    for (auto const& asset : database.records()) {
        if (auto const* set = asset.get<assets::AnimationSetAsset>()) {
            skins += set->skins.size();
            clips += set->clips.size();
            for (auto const& clip : set->clips) {
                tracks += clip.tracks.size();
            }
        }
        if (auto const* mesh = asset.get<assets::StaticMeshAsset>()) {
            for (auto const& primitive : mesh->primitives) {
                morph_primitives += !primitive.mesh->morph_targets.empty();
                skinned_primitives += !primitive.mesh->skin_vertices.empty();
            }
        }
    }
    report["retained"] = {{"skins", skins},
                          {"animations", clips},
                          {"animation_channels", tracks},
                          {"morph_primitives", morph_primitives},
                          {"skinned_primitives", skinned_primitives}};
    for (auto const entity : graph.entities()) {
        if (graph.get<scene::ParentComponent>(entity).entity != 0) {
            continue;
        }
        auto const options = scene::material_variant_options(graph, database, entity);
        for (auto const& choice : options.choices) {
            auto       variant = graph;
            bool const changed = scene::apply_material_variant(variant, database, entity, choice.key);
            auto       variant_world = scene::extract_render_world(variant, database);
            Json       evaluated = summarize(variant_world);
            evaluated["root"] = entity;
            evaluated["key"] = choice.key;
            evaluated["name"] = choice.name;
            evaluated["changed_slots"] = changed;
            evaluated["effective_preset"] = scene::material_variant_options(variant, database, entity).selected_key.value_or("custom");
            report["material_variants"].push_back(std::move(evaluated));
        }
    }
    auto const players = animation.playback();
    for (auto const& player : players) {
        animation.play(player.entity, false);
    }
    for (auto const& player : players) {
        auto const* source = database.find(player.source)->get<assets::AnimationSetAsset>();
        report["players"].push_back({{"entity", player.entity},
                                     {"clips", source->clips.size()},
                                     {"skins", source->skins.size()},
                                     {"source_nodes", source->nodes.size()}});
        for (std::uint32_t clip = 0; clip < source->clips.size(); ++clip) {
            animation.select_clip(player.entity, clip);
            for (float fraction : {0.F, .25F, .5F, .75F, 1.F}) {
                float const time = source->clips[clip].duration_seconds * fraction;
                animation.seek(player.entity, time);
                auto world = scene::extract_render_world(graph, database, &animation);
                auto repeat = scene::extract_render_world(graph, database, &animation);
                unchanged_meshes(world, repeat);
                Json pose = summarize(world);
                pose["player"] = player.entity;
                pose["clip"] = clip;
                pose["clip_name"] = source->clips[clip].name;
                pose["fraction"] = fraction;
                pose["time_seconds"] = time;
                pose["paused_mesh_reuse"] = true;
                pose["optics"] = inspect_optics(graph, database, animation);
                report["poses"].push_back(std::move(pose));
            }
        }
    }
    auto const repeated = scene::extract_render_world(graph, database, &animation);
    static_cast<void>(summarize(repeated));
    require(scene::encode_native_graph(graph) == before, "CPU playback changed the authored graph or persistent clock.");
    report["authored_graph_unchanged"] = true;
    report["gpu_render_verified"] = false;
    return report;
}
} // namespace

int tajs::application::run_gltf_runtime_probe(int argc, wchar_t** argv) {
    Json report;
    int  code = 0;
    try {
        if (argc != 4) {
            throw std::invalid_argument("Usage: TajsEngine --gltf-runtime-probe <project.tproject> <composition-id> <report.json>");
        }
        std::wstring id(argv[2]);
        report = run(std::filesystem::path(argv[1]), assets::parse_asset_id(std::string(id.begin(), id.end())));
    } catch (std::exception const& error) {
        report = {{"schema_version", 1}, {"status", "failed"}, {"reason", error.what()}};
        code = 1;
    }
    if (argc == 4) {
        std::ofstream output{std::filesystem::path(argv[3])};
        output << report.dump(2) << '\n';
    }
    std::cout << report.dump() << '\n';
    return code;
}
