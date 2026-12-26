#include "tools/capture/experiment_storage.h"

#include "engine/assets/engine_content.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/platform/subprocess.h"
#include "engine/scene/scene_instances.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <set>

namespace tajs::capture {
namespace fs = std::filesystem;
namespace {
using document_json::Json;
using document_json::read_id;
using document_json::read_number;
using document_json::read_unsigned;

std::span<std::uint8_t const> bytes_of(std::string_view text) { return {reinterpret_cast<std::uint8_t const*>(text.data()), text.size()}; }

void write_bytes(fs::path const& path, std::span<std::uint8_t const> bytes) {
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(path, std::ios::binary);
    out.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
}

std::string text_path(fs::path const& path) {
    auto const text = path.generic_u8string();
    return {reinterpret_cast<char const*>(text.data()), text.size()};
}

fs::path pending_directory(fs::path const& destination, unsigned process) {
    // A killed worker cannot unwind its publisher. Give the launcher one
    // exact path to retire without enumerating other captures or replays.
    auto const target = assets::hash_asset_bytes(bytes_of(text_path(destination.filename())));
    return destination.parent_path() / std::format(".experiment-pending-{}-{}", process, target.substr(0, 20));
}

fs::path object_path(fs::path const& directory, std::string const& digest) {
    if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos) {
        throw std::invalid_argument("Invalid experiment input digest.");
    }
    return directory / "inputs" / digest;
}

project::ObjectAccess::Bytes read_input(fs::path const& root, std::string const& hash, std::uint64_t size) {
    auto const      path = object_path(root, hash);
    std::error_code error;
    if (size > std::numeric_limits<std::streamsize>::max() || fs::file_size(path, error) != size || error) {
        throw std::runtime_error(std::format("Missing or incomplete experiment input {} (expected {} bytes).", hash, size));
    }
    std::ifstream                input(path, std::ios::binary);
    project::ObjectAccess::Bytes bytes(size);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)) ||
        input.peek() != std::char_traits<char>::eof() || assets::hash_asset_bytes(bytes) != hash) {
        throw std::runtime_error("Experiment input changed or is unreadable: " + hash);
    }
    return bytes;
}

Json vec(DirectX::XMFLOAT3 v) { return {v.x, v.y, v.z}; }

DirectX::XMFLOAT3 vector3(Json const& value) { return {read_number(value.at(0)), read_number(value.at(1)), read_number(value.at(2))}; }

Json camera_record(scene::Camera const& c) {
    return {{"position_m", vec(c.position)},
            {"yaw_rad", c.yaw},
            {"pitch_rad", c.pitch},
            {"roll_rad", c.roll},
            {"near_m", c.near_distance_m},
            {"far_m", c.far_distance_m},
            {"vertical_fov_degrees", c.vertical_fov_degrees},
            {"orthographic", c.projection_kind == scene::CameraProjection::Orthographic},
            {"aspect_ratio", c.aspect_ratio},
            {"orthographic_width_m", c.orthographic_width_m},
            {"orthographic_height_m", c.orthographic_height_m},
            {"medium_absorption", vec(c.medium_absorption)},
            {"medium_scattering", vec(c.medium_scattering)},
            {"medium_anisotropy", c.medium_anisotropy},
            {"reflected_y", c.reflected_y},
            {"aperture_f_number", c.aperture_f_number}};
}

scene::Camera camera_from(Json const& v) {
    scene::Camera c{.position = vector3(v.at("position_m")),
                    .yaw = read_number(v.at("yaw_rad")),
                    .pitch = read_number(v.at("pitch_rad")),
                    .near_distance_m = read_number(v.at("near_m")),
                    .far_distance_m = read_number(v.at("far_m")),
                    .vertical_fov_degrees = read_number(v.at("vertical_fov_degrees")),
                    .projection_kind =
                        v.at("orthographic").get<bool>() ? scene::CameraProjection::Orthographic : scene::CameraProjection::Perspective,
                    .aspect_ratio = read_number(v.at("aspect_ratio")),
                    .orthographic_width_m = read_number(v.at("orthographic_width_m")),
                    .orthographic_height_m = read_number(v.at("orthographic_height_m")),
                    .roll = read_number(v.at("roll_rad")),
                    .medium_absorption = vector3(v.at("medium_absorption")),
                    .medium_scattering = vector3(v.at("medium_scattering")),
                    .medium_anisotropy = read_number(v.at("medium_anisotropy")),
                    .reflected_y = v.at("reflected_y").get<bool>(),
                    .aperture_f_number = read_number(v.at("aperture_f_number"))};
    scene::validate_camera_clip(c);
    return c;
}

} // namespace

Json storage::definition_record(Experiment const& e) {
    Json variants = Json::array(), diagnostics = Json::array(), clips = Json::array();
    for (auto const& variant : e.variants) {
        variants.push_back({{"primary", storage::primary_key(variant.primary)}, {"shadows", storage::shadow_key(variant.shadows)}});
    }
    for (auto diagnostic : e.diagnostics) {
        diagnostics.push_back(storage::output_key(diagnostic));
    }
    for (auto const& clip : e.clips) {
        if (clip.transition) {
            throw std::invalid_argument("The Edit viewport cannot preserve a gameplay clip transition.");
        }
        clips.push_back({{"entity", clip.entity},
                         {"source", assets::asset_id_string(clip.source)},
                         {"clip", clip.clip},
                         {"seconds", clip.time_seconds},
                         {"playing", clip.playing}});
    }
    Json sky = nullptr;
    if (e.sky) {
        sky = {{"date", e.sky->date}, {"hours", e.sky->hours}, {"playing", e.sky->playing}};
    }
    return {{"scene", assets::asset_id_string(e.scene)},
            {"project", assets::asset_id_string(e.project)},
            {"working_state", e.working_state},
            {"render_settings", Json::parse(scene::encode_render_settings(e.settings))},
            {"width", e.width},
            {"height", e.height},
            {"camera", camera_record(e.camera)},
            {"camera_entity", e.camera_entity},
            {"hidden", e.hidden},
            {"clips", clips},
            {"sky_clock", sky},
            {"particle_time_ns", e.particle_time.count()},
            {"variants", variants},
            {"diagnostics", diagnostics},
            {"light_slot", e.light_slot}};
}

namespace {
Experiment read_definition(Json const& v) {
    Experiment e;
    e.scene = read_id(v.at("scene"));
    e.project = assets::parse_asset_id(v.at("project").get<std::string>());
    e.working_state = v.at("working_state").get<bool>();
    e.settings = scene::decode_render_settings(v.at("render_settings").dump());
    e.width = read_unsigned<unsigned>(v.at("width"));
    e.height = read_unsigned<unsigned>(v.at("height"));
    if (!e.width || !e.height || e.width > 16384 || e.height > 16384) {
        throw std::invalid_argument("Experiment dimensions must be in the range 1 to 16384.");
    }
    e.camera = camera_from(v.at("camera"));
    e.camera_entity = read_unsigned(v.at("camera_entity"));
    for (auto const& item : v.at("hidden")) {
        e.hidden.push_back(read_unsigned(item));
    }
    for (auto const& item : v.at("clips")) {
        e.clips.push_back({.entity = read_unsigned(item.at("entity")),
                           .source = read_id(item.at("source")),
                           .clip = read_unsigned<unsigned>(item.at("clip")),
                           .time_seconds = item.at("seconds").get<double>(),
                           .playing = item.at("playing").get<bool>()});
    }
    e.particle_time = std::chrono::nanoseconds(read_unsigned<std::int64_t>(v.at("particle_time_ns")));
    e.light_slot = read_unsigned<unsigned>(v.at("light_slot"));
    auto const& variants = v.at("variants");
    if (variants.size() != 2) {
        throw std::invalid_argument("A matched comparison requires variants A and B.");
    }
    for (std::size_t i = 0; i < 2; ++i) {
        auto const& input = variants.at(i);
        auto const& primary = input.at("primary");
        if (primary != "raster" && primary != "software_ray") {
            throw std::invalid_argument("Unknown experiment primary visibility.");
        }
        auto const method = std::ranges::find_if(renderer::techniques, [&](auto const& technique) {
            return text_path(technique.file_stem) == input.at("shadows").get_ref<std::string const&>();
        });
        if (method == renderer::techniques.end()) {
            throw std::invalid_argument("Unknown experiment shadow technique.");
        }
        e.variants[i] = {primary == "raster" ? scene::PrimaryVisibility::Raster : scene::PrimaryVisibility::SoftwareRay,
                         static_cast<renderer::Technique>(method - renderer::techniques.begin())};
    }
    for (auto const& name : v.at("diagnostics")) {
        auto const output = std::ranges::find(diagnostic_outputs, name.get<std::string>(), storage::output_key);
        if (output == diagnostic_outputs.end() || std::ranges::find(e.diagnostics, *output) != e.diagnostics.end()) {
            throw std::invalid_argument("Unknown or repeated experiment output.");
        }
        e.diagnostics.push_back(*output);
    }
    return e;
}

std::set<assets::AssetId> closure(assets::AssetId scene, assets::AssetDatabase const& database) {
    std::set<assets::AssetId>    ids;
    std::vector<assets::AssetId> pending{scene};
    while (!pending.empty()) {
        auto const id = pending.back();
        pending.pop_back();
        if (!ids.insert(id).second) {
            continue;
        }
        auto const* record = database.find(id);
        if (!record) {
            throw std::runtime_error("Missing native Scene dependency " + assets::asset_id_string(id));
        }
        auto const dependencies = record->dependencies();
        pending.insert(pending.end(), dependencies.begin(), dependencies.end());
    }
    return ids;
}
} // namespace

namespace storage {
std::string output_key(renderer::Output output) { return text_path(renderer::outputs.at(static_cast<unsigned>(output)).file_stem); }
std::string shadow_key(renderer::Technique shadows) { return text_path(renderer::techniques.at(static_cast<unsigned>(shadows)).file_stem); }
std::string primary_key(scene::PrimaryVisibility primary) {
    return primary == scene::PrimaryVisibility::Raster ? "raster" : "software_ray";
}

void publish_directory(fs::path destination, std::function<void(fs::path const&)> const& write) {
    destination = fs::absolute(destination).lexically_normal();
    if (destination.filename().empty()) {
        destination = destination.parent_path();
    }
    if (fs::exists(destination)) {
        throw std::invalid_argument("Choose a new experiment directory. Existing files are preserved at " + text_path(destination));
    }
    fs::create_directories(destination.parent_path());
    auto const staging = pending_directory(destination, platform::current_process_id());
    if (!fs::create_directory(staging)) {
        throw std::runtime_error("Could not reserve experiment storage.");
    }
    try {
        write(staging);
        fs::rename(staging, destination);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        throw;
    }
}

void write_json(fs::path const& path, Json const& value) { write_bytes(path, bytes_of(value.dump(2) + "\n")); }
Json read_json(fs::path const& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Missing or unreadable experiment record " + text_path(path));
    }
    return Json::parse(input);
}
} // namespace storage

void discard_interrupted_first_run(fs::path const& directory, unsigned completed_process) {
    if (completed_process) {
        fs::remove_all(pending_directory(directory / "first", completed_process));
    }
}

void preserve_experiment(Experiment const& experiment, assets::AssetDatabase const& database, fs::path const& directory) {
    auto const ids = closure(experiment.scene, database);
    storage::publish_directory(directory, [&](fs::path const& root) {
        fs::create_directory(root / "inputs");
        project::ObjectAccess store;
        store.write = [&](std::string const& digest, std::span<std::uint8_t const> bytes) {
            auto const path = object_path(root, digest);
            if (!fs::exists(path)) {
                write_bytes(path, bytes);
            }
        };
        store.retain = [&](std::string const& digest, std::uint64_t size) {
            auto const path = object_path(root, digest);
            return fs::exists(path) && fs::file_size(path) == size;
        };
        auto inputs = Json::array();
        for (auto id : ids) {
            auto const& record = *database.find(id);
            bool const  builtin = assets::reserved_engine_id(id);
            auto const  encoded = assets::encode_native_asset(record, builtin ? project::ObjectAccess{} : store);
            auto const  hash = assets::hash_asset_bytes(bytes_of(encoded));
            if (!builtin) {
                store.write(hash, bytes_of(encoded));
            }
            inputs.push_back({{"id", assets::asset_id_string(id)},
                              {"name", record.name},
                              {"folder", text_path(record.folder)},
                              {"revision", record.revision},
                              {"bytes", encoded.size()},
                              {"sha256", hash},
                              {"engine_content", builtin}});
        }
        Json manifest = {{"schema", 1U}, {"definition", storage::definition_record(experiment)}, {"assets", std::move(inputs)}};
        manifest["identity"] = assets::hash_asset_bytes(bytes_of(manifest.dump()));
        storage::write_json(root / "experiment.json", manifest);
        // Verify the self-contained inputs through the same reader as replay.
        static_cast<void>(load_experiment(root));
    });
}

PreservedExperiment load_experiment(fs::path const& directory) {
    auto manifest = storage::read_json(directory / "experiment.json");
    if (manifest.at("schema") != 1) {
        throw std::invalid_argument("Unsupported experiment schema.");
    }
    auto const identity = manifest.at("identity").get<std::string>();
    manifest.erase("identity");
    if (assets::hash_asset_bytes(bytes_of(manifest.dump())) != identity) {
        throw std::runtime_error("The preserved experiment definition or input list changed.");
    }
    auto const&           definition = manifest.at("definition");
    auto                  experiment = read_definition(definition);
    project::ObjectAccess store;
    store.read = [root = fs::absolute(directory)](std::string const& hash, std::uint64_t size) { return read_input(root, hash, size); };
    std::set<assets::AssetId>        ids;
    std::vector<assets::AssetRecord> records;
    std::set<std::string>            archives;
    for (auto const& entry : manifest.at("assets")) {
        auto const id = read_id(entry.at("id"));
        if (!ids.insert(id).second || entry.at("engine_content") != assets::reserved_engine_id(id)) {
            throw std::runtime_error("Invalid or duplicate experiment asset.");
        }
        auto const hash = entry.at("sha256").get<std::string>();
        if (assets::reserved_engine_id(id)) {
            auto const* record = assets::engine_asset(id);
            if (!record || assets::hash_asset_bytes(bytes_of(assets::encode_native_asset(*record, {}))) != hash) {
                throw std::runtime_error("Required Engine Content is unavailable or changed: " + assets::asset_id_string(id));
            }
            continue;
        }
        auto const bytes = store.read(hash, read_unsigned(entry.at("bytes")));
        auto&      record =
            records.emplace_back(assets::decode_native_asset({reinterpret_cast<char const*>(bytes.data()), bytes.size()}, store));
        if (record.id != id || record.name != entry.at("name").get_ref<std::string const&>() || record.revision != entry.at("revision")) {
            throw std::runtime_error("Preserved asset identity does not match the experiment.");
        }
        record.folder = project::native_files::utf8_path(entry.at("folder").get_ref<std::string const&>());
        if (record.import_provenance) {
            for (auto const& file : record.import_provenance->snapshot.files) {
                if (file.size && archives.insert(file.fingerprint).second) {
                    static_cast<void>(store.read(file.fingerprint, file.size));
                }
            }
        }
    }
    auto database = assets::AssetDatabase::from_records(records);
    if (closure(experiment.scene, database) != ids) {
        throw std::runtime_error("Experiment dependencies differ from the recorded Scene.");
    }
    auto const* source = database.find(experiment.scene)->get<assets::SceneAsset>();
    if (!source) {
        throw std::invalid_argument("An experiment requires a native Scene.");
    }
    auto const& sky = definition.at("sky_clock");
    if (!sky.is_null()) {
        auto const  resolved = scene::instantiate_scene(source->graph, database);
        auto const* environment = scene::authored_environment(resolved);
        if (!environment || !environment->sky_clock || !scene::environment_sky(*environment, database)) {
            throw std::invalid_argument("The preserved sky clock has no matching environment.");
        }
        auto& clock = experiment.sky.emplace(*environment->sky_clock);
        clock.date = read_unsigned<unsigned>(sky.at("date"));
        clock.hours = read_number(sky.at("hours"));
        clock.playing = sky.at("playing").get<bool>();
        static_cast<void>(scene::evaluate_sky_clock(clock));
    }
    return {std::move(experiment), std::move(database), identity};
}

scene::RenderWorldSnapshot PreservedExperiment::evaluate() const {
    auto const&            e = definition;
    auto const&            authored = database.find(e.scene)->get<assets::SceneAsset>()->graph;
    scene::AnimationSystem animation(scene::AnimationSystem::Playback::Manual);
    if (!e.clips.empty()) {
        auto resolved = scene::instantiate_scene(authored, database);
        animation.evaluate(resolved, database);
        auto const players = animation.playback();
        if (players.size() != e.clips.size()) {
            throw std::runtime_error("The preserved animation players do not match the Scene.");
        }
        for (std::size_t i = 0; i < players.size(); ++i) {
            auto const& clip = e.clips[i];
            if (clip.entity != players[i].entity || clip.source != players[i].source) {
                throw std::runtime_error("The preserved clip belongs to a different player.");
            }
            if (!players[i].clip_count) {
                // A bind-pose hierarchy contributes nodes, but has no clock to seek.
                if (clip.clip || clip.time_seconds != 0 || clip.playing) {
                    throw std::invalid_argument("A bind pose cannot restore an active clip.");
                }
                continue;
            }
            animation.restore_clock(clip.entity, clip.clip, clip.time_seconds, clip.playing, {});
        }
    }
    auto world = scene::extract_render_world(authored, database, &animation, e.sky ? &*e.sky : nullptr,
                                             {.entity = e.camera_entity, .clipping = e.settings.camera_clipping(), .hidden = e.hidden},
                                             e.particle_time);
    world.camera = e.camera;
    scene::stream_render_cells(world, e.camera.position);
    if (!world.excluded_cells.empty()) {
        throw std::runtime_error("The complete Scene does not fit the matched capture. Some World cells would be missing.");
    }
    return world;
}
} // namespace tajs::capture
