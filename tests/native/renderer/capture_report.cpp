#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/geometry_inventory.h"
#include "tests/support/environment.h"
#include "application/options.h"
#include "tests/support/graphics.h"
#include "engine/core/document_json.h"
#include "engine/renderer/frame/settings_report.h"
#include "tools/capture/capture.h"
#include "tools/capture/experiment_storage.h"
#include "engine/assets/engine_content.h"
#include "engine/scene/authoring.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"
#include "engine/platform/png.h"
#include "tests/support/lab_fixture.h"

#include <objbase.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <string>
#include <vector>

namespace {
tajs::capture::CaptureOptions parse_capture(std::vector<std::wstring> arguments) {
    std::vector<wchar_t*> argv;
    for (auto& argument : arguments) {
        argv.push_back(argument.data());
    }
    return tajs::application::parse_options(static_cast<int>(argv.size()), argv.data()).capture;
}

std::vector<std::wstring> receiver_arguments(std::wstring const& receiver) {
    return {L"TajsEngine", L"--capture-dir", L"out", L"--shadow-receiver", receiver,       L"--output",
            L"lighting",   L"--technique",   L"ray", L"--capture-report",  L"report.json", L"--size",
            L"8x6"};
}

void verify_png_in_mta(const std::filesystem::path& target) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        throw std::runtime_error("Could not initialize the capture test's multithreaded COM apartment.");
    }
    struct Uninitialize {
        ~Uninitialize() { CoUninitialize(); }
    } com;

    const std::vector<std::uint8_t> pixel{23, 71, 119, 255};
    tajs::platform::write_png(target, 1, 1, pixel);
    APTTYPE          apartment{};
    APTTYPEQUALIFIER qualifier{};
    if (FAILED(CoGetApartmentType(&apartment, &qualifier)) || apartment != APTTYPE_MTA) {
        throw std::runtime_error("PNG export must leave the caller's COM apartment active.");
    }
    std::ifstream                   input(target, std::ios::binary);
    const std::vector<std::uint8_t> encoded(std::istreambuf_iterator<char>(input), {});
    const auto                      decoded = tajs::platform::decode_texture_image(encoded);
    if (decoded.width != 1 || decoded.height != 1 || decoded.pixels != pixel) {
        throw std::runtime_error("A PNG exported from a multithreaded COM apartment must round-trip its pixels.");
    }
}
}

TEST(RendererCaptureReport, SourceContractsGroupPlacementsAndExposeUnsupportedQueries) {
    using namespace tajs;
    using namespace renderer;
    scene::RenderWorldSnapshot world;
    auto                       mesh = std::make_shared<assets::MeshAsset>();
    mesh->topology = assets::MeshTopology::Lines;
    world.sections.resize(2);
    for (auto& row : world.sections)
        row.mesh = mesh;
    capture::CaptureReport report{.width = 16, .height = 16};
    auto&                  frame = report.scenes.emplace_back().captures.emplace_back();
    frame.plan = make_frame_plan({}, {.has_instances = true, .has_nontriangles = true});
    frame.plan.geometry_sources = std::make_shared<GeometryInventory>(world);
    std::ostringstream stream;
    capture::write_capture_report(stream, report);
    auto const  data = document_json::Json::parse(stream.str());
    auto const& sources = data.at("scenes").at(0).at("captures").at(0).at("geometry_sources");
    ASSERT_EQ(sources.size(), 1U);
    EXPECT_EQ(sources.at(0).at("count"), 2);
    EXPECT_EQ(sources.at(0).at("topology"), "lines");
    EXPECT_EQ(sources.at(0).at("ray_query"), "unsupported");
    EXPECT_EQ(sources.at(0).at("exact_rays"), false);
    EXPECT_NE(sources.at(0).at("limitation"), "");
}

TEST(RendererCaptureReport, ShadowReceiverKeepsOriginalAndProjectedPositions) {
    using namespace tajs;
    using namespace renderer;
    capture::CaptureReport report{.width = 16, .height = 16};
    auto&                  frame = report.scenes.emplace_back().captures.emplace_back();
    auto&                  result = frame.shadow_receiver.emplace();
    result.receiver = ShadowParticipant{1, 0, 7, 0};
    result.sample.request = {8, 8, 0};
    result.sample.selection = ReceiverSelection::Evaluated;
    result.sample.position_m = {1.F, 2.F, 3.F};
    result.sample.bias_m = {.125F, -.25F, .5F};
    auto const snapshot = [&] {
        std::ostringstream stream;
        capture::write_capture_report(stream, report);
        auto const data = document_json::Json::parse(stream.str());
        return data.at("scenes").at(0).at("captures").at(0).at("shadow_receiver");
    };
    EXPECT_FALSE(snapshot().contains("composited_entity"));
    frame.composited_entity = 0x100000003ULL;
    auto const layered = snapshot();
    EXPECT_EQ(layered.at("composited_entity"), 0x100000003ULL);
    EXPECT_EQ(layered.at("receiver").at("entity"), 1U);
    for (auto light : {0U, 1U}) {
        result.sample.request.light = light;
        for (bool ray : {false, true}) {
            frame.plan = make_frame_plan(FrameOptions{.technique = ray ? Technique::RayTraced : Technique::Hard}, {.has_instances = true});
            result.source = ray ? ReceiverSource::Ray : ReceiverSource::Map;
            result.sample.flags = (ray ? unsigned(RayIssued) : MapAttempted | MapCovered) | ProjectionAttempted | ReceiverProjected;
            result.sample.origin_m = ray ? DirectX::XMFLOAT3{4.125F, 4.75F, 6.5F} : DirectX::XMFLOAT3{4.F, 5.F, 6.F};
            auto const sample = snapshot();
            EXPECT_EQ(sample.at("position_m"), (document_json::Json{1, 2, 3}));
            EXPECT_EQ(sample.at("source_projection").at("status"), "applied");
            EXPECT_EQ(sample.at("source_projection").at("anchor_m"), (document_json::Json{4, 5, 6}));
            EXPECT_EQ(sample.contains("geometric_normal"), light == 0U);
            if (ray)
                EXPECT_EQ(sample.at("ray").at("origin_m"), (document_json::Json{4.125, 4.75, 6.5}));
            result.sample.flags &= ~ReceiverProjected;
            auto const declined = snapshot();
            EXPECT_EQ(declined.at("source_projection").at("status"), "declined");
            EXPECT_TRUE(declined.at("source_projection").at("anchor_m").is_null());
            result.sample.flags |= ProjectionAmbiguous;
            auto const ambiguous = snapshot();
            EXPECT_EQ(ambiguous.at("source_projection").at("status"), "ambiguous");
            EXPECT_TRUE(ambiguous.at("source_projection").at("anchor_m").is_null());
        }
    }
}

TEST(RendererCaptureReport, DeferredMapHasNoVisibilitySource) {
    using namespace tajs;
    using namespace renderer;
    capture::CaptureReport report{.width = 16, .height = 16};
    auto&                  frame = report.scenes.emplace_back().captures.emplace_back();
    frame.plan = make_frame_plan(FrameOptions{.technique = Technique::Filtered}, {.has_instances = true, .has_local_shadow_views = true});
    auto& result = frame.shadow_receiver.emplace();
    result.source = ReceiverSource::Suppressed;
    result.receiver = ShadowParticipant{1, 0, 0, 0};
    result.sample.request = {8, 8, 1};
    result.sample.selection = ReceiverSelection::Suppressed;
    result.sample.flags = MapAttempted | DeferredMap;
    result.sample.region = 3;
    std::ostringstream stream;
    capture::write_capture_report(stream, report);
    auto const  data = document_json::Json::parse(stream.str());
    auto const& sample = data.at("scenes").at(0).at("captures").at(0).at("shadow_receiver");
    EXPECT_EQ(sample.at("source"), "suppressed");
    EXPECT_FALSE(sample.contains("source_projection"));
    EXPECT_EQ(sample.at("fallback"), "deferred_map");
    EXPECT_EQ(sample.at("map_weight"), 0.F);
    EXPECT_EQ(sample.at("ray_weight"), 0.F);
    EXPECT_TRUE(sample.at("ray").is_null());
    auto const& map = sample.at("map");
    EXPECT_EQ(map.at("region"), 3);
    EXPECT_EQ(map.at("deferred"), true);
    EXPECT_EQ(map.at("covered"), false);
    EXPECT_TRUE(map.at("visibility").is_null());
    EXPECT_FALSE(map.contains("replacement_denied"));
}

TEST(RendererCaptureReport, CachedProductsKeepTheirProducerWithoutConsumingInputs) {
    using namespace tajs;
    using namespace renderer;
    capture::CaptureReport report{.width = 16, .height = 16};
    auto&                  frames = report.scenes.emplace_back().captures;
    FrameOptions           frame;
    frame.output = Output::PathReference;
    auto plan = make_frame_plan(frame, {.ray_scene = RaySceneStatus::Populated});
    plan.set_reference_cached(false);
    frames.emplace_back().plan = plan;
    plan.set_reference_cached(true);
    frames.emplace_back().plan = plan;
    std::ostringstream stream;
    capture::write_capture_report(stream, report);
    auto const  data = document_json::Json::parse(stream.str());
    auto const& captures = data.at("scenes").at(0).at("captures");
    auto const& active = captures.at(0).at("products");
    EXPECT_EQ(active.at("reference_radiance").at("producer"), "reference");
    auto const& cached = captures.at(1).at("products");
    EXPECT_TRUE(cached.at("ray_scene").at("consumers").empty());
    EXPECT_TRUE(active.at("ray_scene").at("cached_dependents").empty());
    EXPECT_EQ(cached.at("ray_scene").at("cached_dependents").at(0), "reference");
    auto const& radiance = cached.at("reference_radiance");
    EXPECT_EQ(radiance.at("producer"), "reference");
    EXPECT_EQ(radiance.at("source"), "cache");
    EXPECT_EQ(radiance.at("consumers").at(0), "preview");
    EXPECT_EQ(radiance.at("selected"), true);
}

TEST(RendererCaptureReport, ExperimentSelectorsDoNotSilentlyReplaceFrozenInputs) {
    using namespace tajs;
    std::vector<std::wstring> const base{L"TajsEngine", L"--experiment", L"--open",   L"Main.tscene", L"--capture-dir", L"new",
                                         L"--size",     L"64x32",        L"--output", L"normals",     L"--output",      L"uv0"};
    auto const                      accepted = parse_capture(base);
    EXPECT_EQ(accepted.input, std::filesystem::absolute("Main.tscene"));
    EXPECT_EQ(accepted.width, 64U);
    EXPECT_EQ(accepted.height, 32U);
    for (auto const* option : {L"--open", L"--capture-dir", L"--size", L"--output", L"--camera-route"}) {
        auto twice = base;
        twice.emplace_back(option);
        twice.emplace_back(std::wstring_view(option) == L"--size" ? L"32x64" : L"uv0");
        EXPECT_THROW(parse_capture(twice), std::invalid_argument);
    }
    EXPECT_THROW(parse_capture({L"TajsEngine", L"--replay-experiment", L"saved", L"--capture-dir", L"new", L"--size", L"10x20"}),
                 std::invalid_argument);
    EXPECT_THROW(parse_capture({L"TajsEngine", L"--replay-experiment", L"saved", L"--capture-dir", L"new", L"--capture-dir", L"other"}),
                 std::invalid_argument);
}

TEST(RendererCaptureReport, PreservedRunRetainsWorkingPoseVisibilityAndLens) {
    using namespace tajs;
    using namespace std::chrono_literals;
    test::TestDirectory       temp;
    auto const                root = temp.path() / "preserved";
    assets::AssetDatabase     database;
    assets::AnimationSetAsset slide;
    slide.nodes.push_back({.name = "Box"});
    slide.clips.push_back({.name = "Slide",
                           .key = "slide",
                           .duration_seconds = 2,
                           .tracks = {{.property = "translation", .components = 3, .times = {0, 2}, .values = {0, 0, 0, 4, 0, 0}}}});
    auto const           animation = database.create("Animation", slide);
    scene::SceneDocument document;
    auto const           player = document.insert(
        {.name = "Player", .components = {.animation_player = scene::AnimationPlayerComponent{.source = animation, .time_seconds = .25F}}});
    auto const box = document.insert(
        {.name = "Box",
         .parent = player,
         .components = {.static_mesh = scene::StaticMeshComponent{.mesh = assets::engine_primitive_id(assets::PrimitiveKind::Box)},
                        .animation_node = scene::AnimationNodeComponent{.index = 0}}});
    // Imported hierarchies can also contribute a bind pose without any clips.
    // Replaying the moving box must not attempt to seek that static player.
    assets::AnimationSetAsset rig;
    rig.nodes.push_back({.name = "Joint"});
    auto const skeleton = database.create("Bind pose", rig);
    auto const still =
        document.insert({.name = "Rig", .components = {.animation_player = scene::AnimationPlayerComponent{.source = skeleton}}});
    auto const joint = document.insert(
        {.name = "Joint",
         .parent = still,
         .components = {.static_mesh = scene::StaticMeshComponent{.mesh = assets::engine_primitive_id(assets::PrimitiveKind::Box)},
                        .animation_node = scene::AnimationNodeComponent{.index = 0}}});
    auto const sky = scene::create_entity(document, database, scene::EntityTemplate::Environment, {});
    document.patch<scene::Environment>(sky, [](auto& value) { value.sky_clock = scene::SkyClock{.hours = 12.F}; });
    auto const          hidden = scene::create_entity(document, database, scene::EntityTemplate::Sphere, {});
    auto const          unrelated = database.create("Unused", assets::SceneAsset{});
    capture::Experiment draft;
    draft.scene = database.create("Review", assets::SceneAsset{document});
    draft.working_state = true;
    draft.hidden = {hidden};
    draft.width = 32;
    draft.height = 24;
    draft.particle_time = 1250ms;
    scene::AnimationSystem preview(scene::AnimationSystem::Playback::Manual);
    preview.evaluate(document, database);
    preview.seek(player, 1.75F);
    preview.play(player, true);
    draft.clips = preview.playback();
    ASSERT_EQ(draft.clips.size(), 2U);
    EXPECT_EQ(draft.clips.back().clip_count, 0U);
    draft.sky = scene::SkyClock{.hours = 15.5F};
    draft.camera.position = {11, 12, 13};
    draft.camera.roll = .125F;
    draft.camera.vertical_fov_degrees = 53.F;
    capture::preserve_experiment(draft, database, root);

    // Replacing the source and its clip must not turn a replay into a new evaluation at authored time.
    database.replace(draft.scene, assets::SceneAsset{});
    slide.clips[0].tracks[0].values[3] = 100;
    database.replace(animation, slide);
    auto const retained = capture::load_experiment(root);
    EXPECT_TRUE(retained.definition.working_state);
    EXPECT_EQ(retained.definition.particle_time, 1250ms);
    EXPECT_FALSE(retained.database.find(unrelated));
    auto const world = retained.evaluate();
    auto const visible = std::ranges::find(world.sections, box, &scene::EvaluatedStaticMeshSection::id);
    ASSERT_NE(visible, world.sections.end());
    EXPECT_FLOAT_EQ(visible->transform._41, 3.5F);
    EXPECT_NE(std::ranges::find(world.sections, joint, &scene::EvaluatedStaticMeshSection::id), world.sections.end());
    EXPECT_EQ(std::ranges::find(world.sections, hidden, &scene::EvaluatedStaticMeshSection::id), world.sections.end());
    ASSERT_TRUE(world.environment.celestial);
    EXPECT_FLOAT_EQ(world.environment.celestial->clock.hours, 15.5F);
    EXPECT_FLOAT_EQ(world.camera.position.y, 12.F);
    EXPECT_FLOAT_EQ(world.camera.roll, .125F);
    EXPECT_FLOAT_EQ(world.camera.vertical_fov_degrees, 53.F);

    auto invalid = capture::load_experiment(root);
    invalid.definition.clips.back().playing = true;
    EXPECT_THROW(static_cast<void>(invalid.evaluate()), std::invalid_argument);

    auto manifest = capture::storage::read_json(root / "experiment.json");
    manifest["definition"]["camera"]["roll_rad"] = 0.F;
    capture::storage::write_json(root / "experiment.json", manifest);
    EXPECT_THROW(capture::load_experiment(root), std::runtime_error);
    auto const partial = temp.path() / "incomplete";
    draft.diagnostics = {renderer::Output::Normals, renderer::Output::Normals};
    EXPECT_THROW(capture::preserve_experiment(draft, database, partial), std::invalid_argument);
    EXPECT_FALSE(std::filesystem::exists(partial));
}

TEST(RendererCaptureReport, MatchedSamplesDistinguishCoverageFullWidthIdsAndCommonDepth) {
    using namespace tajs;
    using document_json::Json;
    test::TestDirectory     temp;
    auto const              root = temp.path();
    constexpr std::uint64_t high = 1ULL << 53;
    Json                    run = {{"width", 6}, {"height", 1}};
    auto const              write = [&](std::string const& side, std::array<std::uint64_t, 6> ids, std::array<float, 6> depth) {
        auto const id_file = side + ".u64";
        auto const depth_file = side + ".pfm";
        auto const triangle_file = side + "-triangles.pfm";
        std::ofstream(root / id_file, std::ios::binary).write(reinterpret_cast<char const*>(ids.data()), sizeof(ids));
        core::LinearImage image{6, 1, {}};
        for (auto d : depth) {
            image.pixels.insert(image.pixels.end(), {d, d, d, 1.F});
        }
        platform::write_pfm(root / depth_file, image);
        // Same entity, different high triangle bits at 2, different
        // section at 4 and the same triangle at 5. The first two pixels
        // are excluded even though the row numbers also disagree.
        bool const a = side == "A";
        image.pixels = {
            a ? 1.F : 9.F, 1, 0, 1, a ? 0.F : 5.F, 0, 0, 1, 1, 8, a ? 1.F : 2.F, 1, 0, 0, 0, 1, a ? 2.F : 4.F, 8, 1, 1, 2, 5, 0, 1};
        platform::write_pfm(root / triangle_file, image);
        auto& rows = run["variants"][side]["observations"];
        for (auto key : {"surface-id", "linear-depth", "lighting"}) {
            rows[key] = {{"available", true},
                         {"raw", std::string_view(key) == "surface-id" ? id_file : depth_file},
                         {"providers", {{"output", Json::object()}}}};
        }
        rows["triangle-identity"] = {{"available", true}, {"raw", triangle_file}, {"providers", {{"output", Json::object()}}}};
    };
    write("A", {high, 0, 7, 0, 7, 7}, {10, 20, 3, 5, 4, 8});
    write("B", {high + 1, 42, 7, 0, 7, 7}, {11, 22, 3.25F, 1, 4.25F, 7.75F});
    ASSERT_NO_THROW(capture::storage::compare_observations(root, run)) << run.dump();
    auto const& ids = run.at("comparisons").at("surface-id");
    EXPECT_EQ(ids.at("samples"), 6);
    EXPECT_EQ(ids.at("different_entities"), 1);
    EXPECT_EQ(ids.at("coverage_changes"), 1);
    EXPECT_EQ(ids.at("probe").at("A"), "9007199254740992");
    EXPECT_EQ(ids.at("probe").at("B"), "9007199254740993");
    auto const& depth = run.at("comparisons").at("linear-depth");
    EXPECT_EQ(depth.at("samples"), 3);
    EXPECT_EQ(depth.at("probe").at("x"), 2);
    EXPECT_EQ(depth.at("peak"), .25);
    EXPECT_EQ(depth.at("rms"), .25);
    auto const& triangles = run.at("comparisons").at("triangle-identity");
    EXPECT_EQ(triangles.at("samples"), 3);
    EXPECT_EQ(triangles.at("changed"), 2);
    EXPECT_FALSE(triangles.contains("rms"));
    EXPECT_FALSE(triangles.contains("peak"));
    EXPECT_EQ(triangles.at("probe").at("x"), 2);
    EXPECT_EQ(triangles.at("different_rows"), 1);
    EXPECT_EQ(triangles.at("different_triangles"), 1);
    EXPECT_EQ(run.at("comparisons").at("lighting").at("samples"), 6);
    EXPECT_EQ(run.at("comparisons").at("lighting").at("peak"), 4);
    auto& other = run.at("variants").at("B").at("observations");
    other["surface-id"]["available"] = false;
    other["lighting"]["providers"]["output"]["excluded_surfaces"] = "transparent";
    ASSERT_NO_THROW(capture::storage::compare_observations(root, run)) << run.dump();
    EXPECT_EQ(run.at("comparisons").at("surface-id").at("status"), "unavailable");
    EXPECT_EQ(run.at("comparisons").at("linear-depth").at("status"), "no_surface_identity");
    EXPECT_EQ(run.at("comparisons").at("triangle-identity").at("status"), "no_surface_identity");
    EXPECT_EQ(run.at("comparisons").at("lighting").at("status"), "incompatible_surfaces");
    EXPECT_FALSE(run.at("comparisons").at("lighting").contains("rms"));
    other["surface-id"]["available"] = true;
    std::ofstream(root / "B.u64", std::ios::binary).put('x');
    EXPECT_THROW(capture::storage::compare_observations(root, run), std::runtime_error);
}

TEST(RendererCaptureReport, ViewportBatchUsesOnlyEditorOutputsAndLeavesReferenceIndependent) {
    using namespace tajs;
    using namespace renderer;
    capture::CaptureOptions options{};
    options.viewport_outputs = true;
    options.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    EXPECT_THROW(static_cast<void>(capture::capture_frames(options, {})), std::invalid_argument);
    options.technique = Technique::Hard;
    scene::RenderSettings settings;
    settings.lighting_transport = scene::LightingTransport::Path;
    auto frames = capture::capture_frames(options, settings);
    for (auto const& frame : frames) {
        EXPECT_FALSE(frame.path_transport);
        EXPECT_TRUE(frame.software_primary());
        ASSERT_TRUE(frame.intent);
        EXPECT_EQ(frame.intent->lighting_transport, scene::LightingTransport::Path);
        EXPECT_EQ(frame.intent->primary_visibility, scene::PrimaryVisibility::Raster);
    }
    ASSERT_EQ(frames.size() + 1, viewport_outputs.size());
    for (auto output : viewport_outputs)
        EXPECT_EQ(std::ranges::count(frames, output, &FrameOptions::output), output == Output::PathReference ? 0 : 1);
    options.output = Output::Depth;
    EXPECT_THROW(static_cast<void>(capture::capture_frames(options, {})), std::invalid_argument);
}

TEST(RendererCaptureReport, ReferenceCaptureUsesFiniteProjectSamplesUnlessOverridden) {
    using namespace tajs;
    using namespace renderer;
    scene::RenderSettings settings;
    settings.path_samples_per_frame = 1;
    settings.path_denoise = true;
    settings.path_max_bounces = 1;
    settings.reference_sample_limit = 9;
    settings.reference_continuous = true;
    settings.reference_max_bounces = 6;
    settings.reference_samples_per_frame = 2;
    settings.reference_seed = 42;
    auto options = parse_capture({L"TajsEngine", L"--capture-dir", L"out", L"--output", L"path-reference"});
    auto frames = capture::capture_frames(options, settings);
    ASSERT_EQ(frames.size(), 1U);
    auto const& request = frames.front();
    EXPECT_EQ(request.output, Output::PathReference);
    EXPECT_FALSE(request.continuous_reference);
    EXPECT_EQ(request.reference_samples, 9U);
    EXPECT_EQ(request.reference_bounces, 6U);
    EXPECT_EQ(request.reference_samples_per_frame, 2.F);
    EXPECT_EQ(request.path_seed, 42U);
    EXPECT_FALSE(request.reference_denoise);
    auto const plan = make_frame_plan(request, {.ray_scene = RaySceneStatus::Populated});
    ASSERT_TRUE(plan.available());
    auto const report = settings_report(plan);
    auto const effective = document_json::Json::parse(report.effective);
    auto const overrides = document_json::Json::parse(report.view_overrides);
    EXPECT_EQ(effective.at("reference_seed"), 42U);
    EXPECT_EQ(effective.at("reference_max_bounces"), 6U);
    EXPECT_TRUE(effective.at("path_max_bounces").is_null());
    EXPECT_FALSE(overrides.contains("reference_seed"));
    EXPECT_EQ(overrides.at("reference_continuous"), false);
    options.path_bounces = 4;
    EXPECT_EQ(capture::capture_frames(options, settings).front().reference_bounces, 4U);
    options = parse_capture({L"TajsEngine", L"--capture-dir", L"out", L"--path-samples", L"7", L"--path-bounces", L"3"});
    frames = capture::capture_frames(options, settings);
    ASSERT_EQ(frames.size(), 1U);
    EXPECT_EQ(frames.front().reference_samples, 7U);
    EXPECT_EQ(frames.front().reference_bounces, 3U);
    EXPECT_EQ(frames.front().intent, settings);
    options.output = Output::Lighting;
    EXPECT_THROW(static_cast<void>(capture::capture_frames(options, settings)), std::invalid_argument);
    options.path_samples = 0;
    EXPECT_THROW(static_cast<void>(capture::capture_frames(options, settings)), std::invalid_argument);
}

TEST(RendererCaptureReport, ProjectChoicesSurviveDisabledRequestsFallbacksAndReferenceOverrides) {
    using namespace tajs;
    using namespace renderer;
    capture::CaptureReport report{.width = 16, .height = 16};
    auto&                  frames = report.scenes.emplace_back().captures;
    scene::RenderSettings  settings;
    settings.shadows_enabled = settings.diffuse_indirect_enabled = settings.specular_indirect_enabled = false;
    settings.shadow_method = scene::ShadowSource::RayTraced;
    settings.specular_indirect = scene::SpecularIndirect::RayTraced;
    settings.diffuse_indirect = scene::DiffuseIndirect::Probes;
    settings.reconstruction_method = scene::ReconstructionMethod::Fsr;
    settings.fsr_quality = scene::FsrQuality::Performance;
    settings.fsr_fallback = scene::FsrFallback::TemporalAA;
    settings.reconstruction_enabled = false;
    settings.mip_streaming_enabled = true;
    auto frame = frame_options(settings);
    frames.emplace_back().plan = make_frame_plan(frame, {.interactive_materials = true});
    frames.back().material_mips = {.streamed = 1,
                                   .pinned = 1,
                                   .chart_builds = 2,
                                   .chart_cache_hits = 7,
                                   .chart_vertices = 240,
                                   .chart_build_ms = .125,
                                   .admitted_mip = 2,
                                   .resident_mip = 3,
                                   .coarser_than_requested = 1};
    // Both resources start at subresource zero. Only the first exposes
    // a coarse suffix of a larger product with a pending refinement.
    frames.back().material_mips.pin_counts[static_cast<unsigned>(MaterialMipPin::Coverage)] = 1;
    auto& payloads = report.scenes.front().footprints.textures;
    payloads.emplace_back().slot = 1U;
    payloads.back().stream = MaterialTextures::TextureFootprint::Stream{0U, 2U, 3U};
    payloads.emplace_back().slot = 2U;
    payloads.back().pin = MaterialMipPin::Coverage;

    settings.shadows_enabled = settings.diffuse_indirect_enabled = settings.specular_indirect_enabled = true;
    settings.reconstruction_enabled = true;
    frame = frame_options(settings);
    frames.emplace_back().plan = make_frame_plan(frame, {.interactive_materials = true});
    select_frame_output(frame, Output::PathReference);
    frames.emplace_back().plan = make_frame_plan(frame, {.ray_scene = RaySceneStatus::Populated});
    frames.emplace_back().plan = make_frame_plan(frame, {});
    // Losing the output after publication must keep the original residency
    // decision visible without inventing an effective rendering method.
    frames.emplace_back().plan = make_frame_plan(
        frame_options(settings),
        {.ray_scene = RaySceneStatus::Populated, .has_instances = true, .visibility_fits_budget = false, .interactive_materials = true});

    std::ostringstream stream;
    capture::write_capture_report(stream, report);
    auto const  data = document_json::Json::parse(stream.str());
    auto const& captures = data.at("scenes").at(0).at("captures");
    auto const& disabled = captures.at(0);
    auto const& mips = disabled.at("material_mips");
    EXPECT_EQ(mips.at("mip_policy"), "projected");
    EXPECT_TRUE(mips.at("full_chain_reader").is_null());
    EXPECT_EQ(mips.at("pin_counts").size(), 1U);
    EXPECT_EQ(mips.at("pin_counts").at("coverage"), 1U);
    auto const& textures = data.at("scenes").at(0).at("texture_payloads");
    ASSERT_EQ(textures.size(), 2U);
    EXPECT_EQ(textures.at(0).at("first_mip"), 0U);
    auto const& product = textures.at(0).at("stream");
    EXPECT_EQ(product.at("requested_mip"), 0U);
    EXPECT_EQ(product.at("admitted_mip"), 2U);
    EXPECT_EQ(product.at("resident_mip"), 3U);
    EXPECT_EQ(mips.at("admitted_mip"), 2U);
    EXPECT_EQ(mips.at("coarser_than_requested"), 1U);
    EXPECT_TRUE(textures.at(1).at("stream").is_null());
    EXPECT_TRUE(textures.at(0).at("pin_reason").is_null());
    EXPECT_EQ(textures.at(1).at("pin_reason"), "coverage");
    EXPECT_EQ(mips.at("chart_builds"), 2);
    EXPECT_EQ(mips.at("chart_cache_hits"), 7);
    EXPECT_EQ(mips.at("chart_vertices"), 240);
    EXPECT_EQ(mips.at("chart_build_ms"), .125);
    auto const& authored = disabled.at("authored_settings");
    EXPECT_EQ(disabled.at("view_overrides"), document_json::Json::object());
    for (auto const& field : scene::render_setting_schema()) {
        SCOPED_TRACE(std::string(field.key));
        EXPECT_TRUE(authored.contains(field.key));
        // These are applied to the camera or scene during extraction.
        if (field.key == "camera_near_m" || field.key == "camera_far_m" || field.key == "gpu_particle_instances")
            continue;
        EXPECT_TRUE(disabled.at("requested_settings").contains(field.key));
        EXPECT_TRUE(disabled.at("effective_settings").contains(field.key));
    }
    EXPECT_EQ(authored.at("shadow_method"), "ray_traced");
    EXPECT_EQ(authored.at("shadow_filter"), "hard");
    EXPECT_TRUE(disabled.at("requested_settings").at("shadow_filter").is_null());
    EXPECT_TRUE(disabled.at("effective_settings").at("shadow_filter").is_null());
    EXPECT_EQ(authored.at("specular_indirect"), "ray_traced");
    EXPECT_EQ(authored.at("diffuse_indirect"), "probes");
    EXPECT_EQ(authored.at("fsr_quality"), "performance");
    for (auto key : {"shadow_method", "specular_indirect", "diffuse_indirect", "reconstruction_method"}) {
        SCOPED_TRACE(key);
        EXPECT_FALSE(disabled.at("inactive_settings").at(key).get<std::string>().empty());
        EXPECT_EQ(disabled.at("requested_settings").at(key), "off");
        EXPECT_EQ(disabled.at("effective_settings").at(key), "off");
    }
    auto const& fallback = captures.at(1);
    EXPECT_TRUE(fallback.at("view_overrides").empty());
    EXPECT_EQ(fallback.at("capabilities").at("ray_scene"), "unavailable");
    EXPECT_FALSE(fallback.at("capabilities").at("fsr_available").get<bool>());
    EXPECT_TRUE(fallback.at("denied_resources").empty());
    auto const& requested = fallback.at("requested_settings");
    auto const& effective = fallback.at("effective_settings");
    EXPECT_EQ(requested.at("shadow_method"), "ray_traced");
    EXPECT_EQ(requested.at("fsr_quality"), "performance");
    EXPECT_TRUE(requested.at("shadow_filter").is_null());
    EXPECT_EQ(effective.at("shadow_method"), "shadow_maps");
    EXPECT_EQ(effective.at("shadow_filter"), "hard");
    EXPECT_EQ(effective.at("specular_indirect"), "environment");
    EXPECT_EQ(effective.at("diffuse_indirect"), "environment");
    // Both shaded readers fell back, but the publication still prepared
    // complete products for their return. Probes precede reflections.
    EXPECT_EQ(fallback.at("material_mips").at("mip_policy"), "ray_shading");
    EXPECT_EQ(fallback.at("material_mips").at("full_chain_reader"), "probes");
    EXPECT_EQ(effective_method_label(frames[1].plan, "mip_streaming_enabled"), L"Full textures · shaded rays");
    EXPECT_EQ(effective.at("reconstruction_method"), "taa");
    EXPECT_TRUE(effective.at("fsr_quality").is_null());
    EXPECT_EQ(fallback.at("providers").at("visibility").at("fallback"), "ray_scene_unavailable");
    EXPECT_EQ(fallback.at("providers").at("reconstruction").at("fallback"), "upscaler_unavailable");

    auto const& reference = captures.at(2);
    EXPECT_EQ(reference.at("authored_settings"), fallback.at("authored_settings"));
    EXPECT_EQ(reference.at("view_overrides").size(), 1U);
    EXPECT_EQ(reference.at("view_overrides").at("output"), "path-reference");
    EXPECT_EQ(reference.at("capabilities").at("ray_scene"), "populated");
    EXPECT_EQ(reference.at("view_overrides"), captures.at(3).at("view_overrides"));
    auto const& paths = reference.at("effective_settings");
    EXPECT_EQ(paths.at("lighting_transport"), "path");
    EXPECT_EQ(paths.at("primary_visibility"), "software_ray");
    EXPECT_EQ(paths.at("primary_material_sampling"), "resident_base_mip");
    EXPECT_EQ(paths.at("material_sampling_policy").at("traced_surface_reason"), "no_ray_gradients");
    EXPECT_EQ(reference.at("material_mips").at("mip_policy"), "fixed_publication");
    EXPECT_EQ(effective_method_label(frames[2].plan, "primary_material_sampling"), L"Resident base mip · no ray gradients");
    EXPECT_FALSE(paths.contains("opaque_shading"));
    EXPECT_EQ(paths.at("shadow_method"), "ray_traced");
    EXPECT_TRUE(paths.at("shadow_filter").is_null());
    EXPECT_EQ(paths.at("diffuse_indirect"), "path");
    EXPECT_EQ(paths.at("specular_indirect"), "path");
    EXPECT_EQ(paths.at("ao_method"), "off");
    EXPECT_EQ(paths.at("reconstruction_method"), "off");
    EXPECT_EQ(effective_method_label(frames[2].plan, "specular_indirect"), L"Path integration");
    EXPECT_EQ(effective_method_label(frames[2].plan, "shadow_method"), L"Software rays");
    EXPECT_TRUE(captures.at(3).at("effective_settings").is_null());
    EXPECT_TRUE(captures.at(3).at("contributions").at("effective").is_null());
    EXPECT_EQ(effective_method_label(frames[3].plan, "lighting_transport"), L"Unavailable");
    EXPECT_EQ(effective_method_label(frames[3].plan, "primary_material_sampling"), L"Unavailable");
    auto const& denied = captures.at(4);
    EXPECT_TRUE(denied.at("effective_settings").is_null());
    EXPECT_EQ(denied.at("material_mips").at("effective_kib"), 0U);
    EXPECT_EQ(denied.at("material_mips").at("mip_policy"), "ray_shading");
    EXPECT_EQ(denied.at("material_mips").at("full_chain_reader"), "probes");
}

TEST(RendererCaptureReport, PrimaryGuidesDiscloseExcludedViewLayers) {
    using namespace tajs::renderer;
    using tajs::document_json::Json;
    FrameAvailability inputs;
    inputs.has_instances = true;
    inputs.has_view_layers = true;
    for (auto guide : {Output::Normals, Output::BaseColor, Output::SurfaceId}) {
        auto const plan = make_frame_plan(geometry_fixture_options(guide), inputs);
        ASSERT_TRUE(plan.available());
        EXPECT_FALSE(plan.executes(Stage::ViewLayers));
        EXPECT_EQ(Json::parse(settings_report(plan).providers).at("output").at("excluded_surfaces"), "view_layers");
    }
    auto const lighting = make_frame_plan(FrameOptions{}, inputs);
    ASSERT_TRUE(lighting.executes(Stage::ViewLayers));
    EXPECT_FALSE(Json::parse(settings_report(lighting).providers).at("output").contains("excluded_surfaces"));
    inputs.has_view_layers = false;
    auto const opaque = make_frame_plan(geometry_fixture_options(Output::Normals), inputs);
    EXPECT_FALSE(Json::parse(settings_report(opaque).providers).at("output").contains("excluded_surfaces"));
}

TEST(RendererCaptureReport, ShadowVisibilityTracksPublishedSlots) {
    using namespace tajs;
    using namespace renderer;
    using document_json::Json;
    FrameOptions frame{.output = Output::ShadowVisibility};
    frame.debug_light = 1U;
    FrameAvailability scene_inputs{.has_instances = true, .light_slots = 2U};
    ASSERT_TRUE(make_frame_plan(frame, scene_inputs).available());
    scene_inputs.light_slots = 1U;
    auto const plan = make_frame_plan(frame, scene_inputs);
    EXPECT_FALSE(plan.available());
    EXPECT_FALSE(plan.executes(Stage::Lighting));
    auto const report = settings_report(plan);
    EXPECT_EQ(Json::parse(report.requested).at("debug_light"), 1U);
    EXPECT_EQ(Json::parse(report.capabilities).at("light_slots"), 1U);
    EXPECT_EQ(Json::parse(report.providers).at("output").at("fallback"), "light_slot_unavailable");
}

TEST(RendererCaptureReport, UnsupportedAndDeniedResourcesHaveDifferentProvenance) {
    using namespace tajs;
    using namespace renderer;
    scene::RenderSettings settings;
    settings.diffuse_indirect = scene::DiffuseIndirect::Probes;
    auto request = frame_options(settings);
    request.presentation_supported = false;
    request.technique = Technique::Off;
    request.indirect_debug = IndirectDebug::DiffuseWeights;
    FrameAvailability inputs{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    auto const        capabilities = inputs;
    inputs.probe_atlas_supported = false;
    auto       plan = make_frame_plan(request, inputs);
    auto const unavailable = settings_report(plan);
    plan.capabilities = capabilities;
    auto const denied = settings_report(plan);
    using document_json::Json;
    EXPECT_FALSE(Json::parse(unavailable.capabilities).at("resources").at("probe_atlas").get<bool>());
    EXPECT_TRUE(Json::parse(unavailable.denied_resources).empty());
    auto const device = Json::parse(denied.capabilities);
    EXPECT_TRUE(device.at("resources").at("probe_atlas").get<bool>());
    EXPECT_FALSE(device.at("presentation_supported").get<bool>());
    EXPECT_EQ(Json::parse(denied.denied_resources), Json::array({"probe_atlas"}));
    EXPECT_EQ(denied.authored, unavailable.authored);
    EXPECT_EQ(denied.view_overrides, unavailable.view_overrides);
    EXPECT_EQ(denied.requested, unavailable.requested);
    EXPECT_EQ(denied.effective, unavailable.effective);
    auto const overrides = Json::parse(denied.view_overrides);
    EXPECT_EQ(overrides.at("indirect_view"), "diffuse-weights");
    EXPECT_EQ(overrides.at("shadow_method"), "off");
    EXPECT_FALSE(overrides.contains("presentation_supported"));
    EXPECT_FALSE(overrides.contains("diffuse_indirect"));
    auto const providers = Json::parse(denied.providers);
    EXPECT_EQ(providers.at("diffuse").at("fallback"), "probe_atlas_unavailable");
    EXPECT_EQ(providers.at("diffuse").at("effective"), "environment_diffuse");
}

TEST(RendererCaptureReport, ContributionsAreIndependentOfEstimatorNames) {
    using namespace tajs;
    using namespace renderer;
    capture::CaptureReport  report{.width = 16, .height = 16};
    auto&                   frames = report.scenes.emplace_back().captures;
    FrameAvailability const ready{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    FrameOptions            frame;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.environment_lighting = false;
    frame.direct_diffuse = false;
    frames.emplace_back().plan = make_frame_plan(frame, ready);

    frame.path_transport = true;
    frame.surface_emission = false;
    frame.direct_specular = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.visible_background = false;
    frame.transmission = false;
    frame.participating_media = false;
    frame.technique = Technique::Off;
    frames.emplace_back().plan = make_frame_plan(frame, ready);
    frame.output = Output::PathReference;
    frame.path_transport = false;
    frame.direct_light_sampling = scene::DirectLightSampling::ReservoirReuse;
    frames.emplace_back().plan = make_frame_plan(frame, ready);

    std::ostringstream stream;
    capture::write_capture_report(stream, report);
    auto const  data = document_json::Json::parse(stream.str());
    auto const& captures = data.at("scenes").at(0).at("captures");
    auto const& composable = captures.at(0);
    EXPECT_TRUE(composable.at("authored_settings").is_null());
    EXPECT_TRUE(composable.at("inactive_settings").is_null());
    EXPECT_TRUE(composable.at("view_overrides").is_null());
    EXPECT_EQ(composable.at("providers").at("specular").at("effective"), "specular_indirect_off");
    EXPECT_EQ(composable.at("specular_indirect").at("effective"), "off");
    auto const& channels = composable.at("contributions").at("effective");
    EXPECT_EQ(channels.at("environment_lighting"), false);
    EXPECT_EQ(channels.at("visible_background"), true);
    EXPECT_EQ(channels.at("direct_diffuse"), false);
    EXPECT_EQ(channels.at("direct_specular"), true);
    EXPECT_EQ(channels.at("indirect_specular"), false);
    EXPECT_EQ(composable.at("transport").at("effective"), "composable");
    EXPECT_EQ(composable.at("transport").at("owners").at("direct_specular"), "surface");
    EXPECT_EQ(composable.at("transport").at("owners").at("indirect_specular"), "off");
    EXPECT_EQ(captures.at(1).at("transport").at("effective"), "path");
    EXPECT_EQ(captures.at(1).at("transport").at("reference_override"), false);
    EXPECT_EQ(captures.at(1).at("transport").at("owners").at("direct_specular"), "off");
    EXPECT_EQ(captures.at(2).at("transport").at("reference_override"), true);
    EXPECT_EQ(captures.at(2).at("transport").at("requested"), "composable");
    EXPECT_EQ(captures.at(2).at("transport").at("effective"), "path");
    EXPECT_EQ(captures.at(2).at("providers").at("primary").at("effective"), "software_primary");
    EXPECT_EQ(captures.at(2).at("providers").at("output").at("effective"), "path_integration");
    EXPECT_EQ(captures.at(2).at("direct_sampling_fallback"), "reference_sampling");
    EXPECT_EQ(captures.at(2).at("transport").at("owners").at("direct_specular"), "path");
    auto const& interactive = captures.at(1).at("contributions");
    auto const& reference = captures.at(2).at("contributions");
    for (auto key : {"surface_emission", "direct_diffuse", "direct_specular", "indirect_diffuse", "indirect_specular",
                     "environment_lighting", "visible_background", "transmission", "participating_media", "shadows"}) {
        SCOPED_TRACE(key);
        EXPECT_EQ(interactive.at("requested").at(key), false);
        EXPECT_EQ(interactive.at("effective").at(key), false);
        EXPECT_EQ(reference.at("requested").at(key), false);
        EXPECT_EQ(reference.at("effective").at(key), true);
    }
    EXPECT_TRUE(captures.at(2).at("specular_indirect").at("effective").is_null());
    auto const reasons = captures.at(2).at("fallback_reasons").get<std::vector<std::string>>();
    EXPECT_EQ(std::ranges::count(reasons, "reference_contributions"), 1);
}

TEST(RendererCaptureReport, ShadowReceiverUsesZeroBasedPixelsAndEvaluatedLightSlots) {
    auto const origin = parse_capture(receiver_arguments(L"0,0,0"));
    ASSERT_TRUE(origin.shadow_receiver);
    EXPECT_EQ(origin.shadow_receiver->x, 0u);
    EXPECT_EQ(origin.shadow_receiver->y, 0u);
    EXPECT_EQ(origin.shadow_receiver->light, 0u);

    auto const corner = parse_capture(receiver_arguments(L"7,5,3"));
    ASSERT_TRUE(corner.shadow_receiver);
    EXPECT_EQ(corner.shadow_receiver->x, 7u);
    EXPECT_EQ(corner.shadow_receiver->y, 5u);
    EXPECT_EQ(corner.shadow_receiver->light, 3u);
}

TEST(RendererCaptureReport, ShadowReceiverRejectsInvalidCoordinatesAndSlots) {
    for (auto const* value : {L"", L"0", L"0,1", L"0,,1", L"0,0,", L"0,1,2,3", L"-1,0,0", L"0,-1,0", L"0,0,-1", L"1.0,0,0",
                              L"0,0,4294967296", L"8,0,0", L"0,6,0"}) {
        SCOPED_TRACE(::testing::Message() << value);
        EXPECT_THROW(parse_capture(receiver_arguments(value)), std::runtime_error);
    }
}

TEST(RendererCaptureReport, ShadowReceiverRequiresOneLightingCaptureWithShadowsAndReport) {
    for (auto const* flag : {L"--output", L"--technique", L"--capture-report"}) {
        SCOPED_TRACE(::testing::Message() << flag);
        auto       args = receiver_arguments(L"0,0,0");
        auto const it = std::ranges::find(args, flag);
        ASSERT_NE(it, args.end());
        args.erase(it, it + 2);
        EXPECT_THROW(parse_capture(args), std::runtime_error);
    }
    EXPECT_THROW(parse_capture({L"TajsEngine", L"--capture-dir", L"out", L"--shadow-receiver", L"0,0,0", L"--output", L"lighting",
                                L"--technique", L"off", L"--capture-report", L"report.json"}),
                 std::runtime_error);
    EXPECT_THROW(parse_capture({L"TajsEngine", L"--capture-dir", L"out", L"--shadow-receiver", L"0,0,0", L"--output", L"depth",
                                L"--technique", L"hard", L"--capture-report", L"report.json"}),
                 std::runtime_error);
    for (auto const& extra : std::vector<std::vector<std::wstring>>{{L"--shadow-receiver", L"1,1,1"},
                                                                    {L"--technique", L"hard"},
                                                                    {L"--output", L"lighting"},
                                                                    {L"--capture-report", L"other.json"},
                                                                    {L"--all-scenes"},
                                                                    {L"--path-samples", L"1"},
                                                                    {L"--indirect-view", L"diffuse-weights"}}) {
        SCOPED_TRACE(::testing::Message() << extra.front());
        auto args = receiver_arguments(L"0,0,0");
        args.insert(args.end(), extra.begin(), extra.end());
        EXPECT_THROW(parse_capture(args), std::runtime_error);
    }
    auto route = receiver_arguments(L"2,3,0");
    route.insert(route.end(), {L"--camera-route", L"route.json"});
    auto const options = parse_capture(route);
    EXPECT_EQ(options.camera_route.filename(), "route.json");
    ASSERT_TRUE(options.shadow_receiver);
    EXPECT_EQ(options.shadow_receiver->x, 2U);
    EXPECT_EQ(options.shadow_receiver->y, 3U);
}

TEST(RendererCaptureReport, FailedPngReplacementPreservesExistingFile) {
    tajs::test::TestDirectory temp;
    auto const                target = temp.path() / "existing.png";
    tajs::platform::write_png(target, 1, 1, {23, 71, 119, 255});

    // Hold a reader without delete sharing so Windows rejects replacement.
    std::ifstream locked(target, std::ios::binary);
    ASSERT_TRUE(locked);
    EXPECT_THROW(tajs::platform::write_png(target, 1, 1, {212, 150, 88, 255}), std::filesystem::filesystem_error);
    const std::vector<std::uint8_t> encoded(std::istreambuf_iterator<char>(locked), {});
    EXPECT_EQ(tajs::platform::decode_texture_image(encoded).pixels, (std::vector<std::uint8_t>{23, 71, 119, 255}));
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(temp.path()), std::filesystem::directory_iterator{}), 1);
}

TEST(RendererCaptureReportGpu, FallbackAndSerializedReport) {
    tajs::test::TestDirectory temp;
    using namespace tajs;
    using namespace renderer;
    const std::filesystem::path assets = tajs::test::shader_assets();
    const std::filesystem::path output = temp.path();
    const auto                  report = capture::capture_batch(
        {
            .input = test::lab_level("Fixture.tscene"),
            .capture_directory = output,
            .gpu_frustum_culling = false,
            .linear_capture = true,
            .shadow_receiver = ShadowReceiverRequest{16, 12, 0},
            .publish_ray_scene = false,
            .width = 32,
            .height = 24,
            .output = Output::Lighting,
            .technique = Technique::RayTraced,
            .camera_entity = {},
        },
        assets);
    if (report.scenes.size() != 1 || report.scenes.front().captures.size() != 1) {
        throw std::runtime_error("Expected one captured frame for the shadow fixture.");
    }
    const auto& frame = report.scenes.front().captures.front();
    if (frame.plan.visibility !=
            ProviderChoice{FrameProvider::RayTracedShadows, FrameProvider::HardShadows, FrameFallback::RaySceneUnavailable} ||
        !frame.plan.executes(Stage::Shadow) || !frame.plan.executes(Stage::Visibility)) {
        throw std::runtime_error("The capture must report its executed raster fallback.");
    }
    if (frame.plan.pass(Stage::Culling).required || frame.timings.measured(Stage::Culling)) {
        throw std::runtime_error("Disabled culling must not appear as a measured pass.");
    }
    if (std::filesystem::file_size(frame.display) == 0 || std::filesystem::file_size(frame.linear) == 0) {
        throw std::runtime_error("Expected readable display and linear artifacts.");
    }
    const auto display_contents = [&] {
        std::ifstream image(frame.display, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(image), std::istreambuf_iterator<char>{});
    };
    const auto original_png = display_contents();
    const auto require_invalid_png = [&](unsigned width, unsigned height, std::vector<std::uint8_t> rgba) {
        try {
            platform::write_png(frame.display, width, height, std::move(rgba));
        } catch (const std::invalid_argument&) {
            if (display_contents() != original_png) {
                throw std::runtime_error("An invalid PNG write changed the existing capture.");
            }
            return;
        }
        throw std::runtime_error("The PNG writer accepted invalid dimensions or pixels.");
    };
    require_invalid_png(1, 1, {1, 2, 3});
    require_invalid_png(std::numeric_limits<unsigned>::max(), 1, {1, 2, 3, 4});
    verify_png_in_mta(output / "mta.png");
    std::ofstream json(output / "capture.json", std::ios::binary | std::ios::trunc);
    json.exceptions(std::ios::failbit | std::ios::badbit);
    capture::write_capture_report(json, report);
    json.close();
    auto const serialized = tajs::document_json::Json::parse(std::ifstream(output / "capture.json"));
    EXPECT_EQ(serialized.at("schema_version"), 1);
    EXPECT_EQ(serialized.at("status"), "success");
    auto const& scene_report = serialized.at("scenes").at(0);
    auto const& uploads = scene_report.at("uploads");
    EXPECT_EQ(uploads.at("ray_blas_pending"), 0U);
    EXPECT_EQ(uploads.at("ray_blas_background"), 0U);
    EXPECT_EQ(uploads.at("ray_atlas_pending"), false);
    EXPECT_EQ(uploads.at("ray_atlas_background"), false);
    EXPECT_EQ(uploads.at("ray_atlas_binary_fallbacks"), 0U);
    EXPECT_EQ(uploads.at("ray_atlas_meshes"), report.scenes.at(0).uploads.ray_atlas_meshes);
    EXPECT_EQ(uploads.at("ray_atlas_node_bytes"), report.scenes.at(0).uploads.ray_atlas_node_bytes);
    EXPECT_EQ(uploads.at("ray_atlas_triangle_bytes"), report.scenes.at(0).uploads.ray_atlas_triangle_bytes);
    auto const&   memory = scene_report.at("gpu_committed_resources");
    auto const&   total = memory.at("total");
    auto const&   subsystems = memory.at("subsystems");
    std::uint64_t summed_bytes = 0;
    std::uint64_t summed_live = 0;
    std::uint64_t summed_pending = 0;
    auto const&   growth = memory.at("optional_growth");
    auto const&   observed = report.scenes.at(0).gpu_memory.admission;
    EXPECT_EQ(growth.at("last_result").get<std::string>(), graphics::admission_name(observed.last));
    EXPECT_EQ(growth.at("charged_bytes"), observed.charged_bytes);
    EXPECT_EQ(growth.at("requested_bytes"), observed.requested_bytes);
    EXPECT_EQ(growth.at("peak_requested_bytes"), observed.peak_requested_bytes);
    EXPECT_EQ(growth.at("peak_growth_bytes"), observed.peak_growth_bytes);
    EXPECT_EQ(growth.at("denials"), observed.denials);
    for (auto const& group : subsystems) {
        summed_bytes += group.at("allocated_bytes").get<std::uint64_t>();
        summed_live += group.at("live_allocations").get<std::uint64_t>();
        summed_pending += group.at("pending_retirement_bytes").get<std::uint64_t>();
    }
    EXPECT_EQ(total.at("allocated_bytes"), summed_bytes);
    EXPECT_EQ(total.at("live_allocations"), summed_live);
    EXPECT_EQ(total.at("pending_retirement_bytes"), summed_pending);
    EXPECT_LE(summed_pending, summed_bytes);
    EXPECT_GE(total.at("peak_allocated_bytes").get<std::uint64_t>(), summed_bytes);
    EXPECT_GT(subsystems.at("Geometry").at("allocated_bytes").get<std::uint64_t>(), 0U);
    EXPECT_GT(subsystems.at("Shadows").at("allocated_bytes").get<std::uint64_t>(), 0U);
    for (auto const* name : {"local_memory", "nonlocal_memory"}) {
        auto const& sample = scene_report.at(name);
        if (!sample.is_null()) {
            auto const usage = sample.at("usage_bytes").get<std::uint64_t>();
            auto const budget = sample.at("budget_bytes").get<std::uint64_t>();
            EXPECT_GE(sample.at("sampled_peak_usage_bytes").get<std::uint64_t>(), usage);
            EXPECT_EQ(sample.at("headroom_bytes"), budget > usage ? budget - usage : 0U);
        }
    }
    auto const& captured = scene_report.at("captures").at(0);
    EXPECT_EQ(captured.at("ray_build_method").at("effective"), "binned_sah");
    EXPECT_EQ(captured.at("ray_instance_builder").at("effective"), "binned_sah");
    EXPECT_EQ(captured.at("ray_instance_rebuild_percent").at("effective"), 0U);
    EXPECT_EQ(captured.at("gpu_binary_bvh").at("requested"), true);
    EXPECT_EQ(captured.at("gpu_binary_bvh").at("effective"), false);
    EXPECT_EQ(uploads.at("ray_gpu_meshes"), 0U);
    EXPECT_EQ(uploads.at("ray_gpu_dispatches"), 0U);
    EXPECT_EQ(uploads.at("ray_node_upload_bytes"), 0U);
    auto const& limits = captured.at("work_limits");
    EXPECT_EQ(limits.at("geometry_detail"), "custom");
    EXPECT_EQ(limits.at("shadow_views_per_frame"), frame.plan.effective.shadow_update_budget);
    EXPECT_EQ(limits.at("ray_builder_fallback"), "ray_scene_unavailable");
    auto const reasons = captured.at("fallback_reasons").get<std::vector<std::string>>();
    EXPECT_EQ(std::ranges::count(reasons, "ray_scene_unavailable"), 1);
    EXPECT_EQ(reasons.size(), frame.plan.fallback_reasons().size());
    for (auto const& reason : reasons)
        EXPECT_FALSE(reason.empty());
    auto const& work = captured.at("shadow_work");
    EXPECT_EQ(work.at("local_deferred"), 0U);
    EXPECT_EQ(work.at("requests").size(), work.at("local_requested").get<unsigned>());
    EXPECT_EQ(uploads.at("ray_gpu_fallback_meshes"), 0U);
    EXPECT_EQ(captured.at("split_ray_triangles").at("effective"), false);
    EXPECT_EQ(captured.at("ray_traversal").at("effective"), "compressed8");
    EXPECT_FALSE(captured.contains("ray_traversal_order"));
    EXPECT_EQ(captured.at("async_software_blas").at("requested"), false);
    EXPECT_EQ(captured.at("async_software_blas").at("effective"), false);
    auto const& visibility = captured.at("providers").at("visibility");
    EXPECT_TRUE(captured.at("providers").contains("reconstruction"));
    EXPECT_EQ(captured.at("specular_indirect").at("requested"), "environment");
    EXPECT_EQ(captured.at("specular_indirect").at("effective"), "environment");
    EXPECT_EQ(captured.at("providers").at("specular").at("effective"), "environment_specular");
    auto const& channels = captured.at("contributions");
    EXPECT_EQ(channels.at("requested").at("shadows"), true);
    EXPECT_EQ(channels.at("effective").at("shadows"), true);
    EXPECT_EQ(channels.at("effective").at("indirect_specular"), true);
    EXPECT_FALSE(captured.at("stages").at("reflections").at("executed").get<bool>());
    auto const& products = captured.at("products");
    EXPECT_FALSE(products.contains("reflections"));
    EXPECT_EQ(products.at("raster_scene").at("source"), "publication");
    EXPECT_EQ(products.at("display_image").at("producer"), "preview");
    EXPECT_EQ(products.at("display_image").at("export"), "display");
    EXPECT_EQ(products.at("visibility").at("producer"), "visibility");
    EXPECT_EQ(products.at("visibility").at("consumers").size(), 1U);
    EXPECT_EQ(products.at("visibility").at("consumers").at(0), "lighting");
    EXPECT_EQ(products.at("directional_shadow").at("source"), "frame");
    EXPECT_EQ(captured.at("frame_generation_inputs").at("requested"), false);
    EXPECT_EQ(captured.at("frame_generation_inputs").at("effective"), false);
    EXPECT_TRUE(captured.at("frame_generation_inputs").at("fallback").is_null());
    ASSERT_TRUE(frame.shadow_receiver);
    auto const& sample = captured.at("shadow_receiver");
    EXPECT_EQ(sample.at("pixel").at(0), 16);
    EXPECT_EQ(sample.at("pixel").at(1), 12);
    EXPECT_EQ(sample.at("light_slot"), 0);
    EXPECT_EQ(sample.at("light_entity"), frame.shadow_receiver->light_entity);
    EXPECT_TRUE(sample.at("caster").is_null());
    EXPECT_TRUE(sample.at("ray").is_null());
    EXPECT_EQ(sample.at("ray_result"), "unknown");
    EXPECT_EQ(visibility.at("requested"), "ray_traced_shadows");
    EXPECT_EQ(visibility.at("effective"), "hard_shadows");
    EXPECT_EQ(visibility.at("fallback"), "ray_scene_unavailable");
    EXPECT_EQ(captured.at("providers").at("primary").at("effective"), "raster");
    EXPECT_FALSE(captured.at("providers").contains("opaque_shading"));
    EXPECT_EQ(captured.at("effective_settings").at("material_resolve"), "fused");
    EXPECT_EQ(captured.at("effective_settings").at("primary_material_sampling"), "raster_gradients");
    EXPECT_EQ(effective_method_label(frame.plan, "primary_material_sampling"), L"Raster gradients");
    EXPECT_EQ(captured.at("effective_settings").at("material_sampling_policy").at("coverage"), "resident_base_mip");
    EXPECT_EQ(captured.at("linear_product"), "composited_scene_radiance");
    EXPECT_EQ(captured.at("indirect_work").at("view"), "none");
    EXPECT_EQ(captured.at("history").at("previous_surface_available"), frame.plan.previous_surface_available);
    EXPECT_EQ(captured.at("history").at("taa_history_used"), frame.plan.temporal_history_used);
    EXPECT_TRUE(captured.at("history").at("path_sample_begin").is_null());
    EXPECT_TRUE(captured.at("indirect_work").at("reflection_queries").is_null());
    EXPECT_TRUE(captured.at("mesh_residency").at("ranges").is_array());
    EXPECT_EQ(captured.at("material_mips").at("effective_kib"), 0U);
    EXPECT_TRUE(captured.at("ray_atlas_update").contains("gpu_copy_bytes"));
    EXPECT_TRUE(captured.at("ray_pose_atlas_update").contains("gpu_copy_bytes"));
    EXPECT_EQ(captured.at("path_denoising"), false);
    EXPECT_EQ(captured.at("stages").at("shadow").at("executed"), true);
    EXPECT_EQ(captured.at("stages").at("culling").at("executed"), false);
    EXPECT_EQ(captured.at("stages").at("shadow_culling").at("executed"), false);
    EXPECT_EQ(captured.at("gpu_occlusion_culling").at("requested"), frame.plan.requested.gpu_occlusion_culling);
    EXPECT_EQ(captured.at("gpu_occlusion_culling").at("effective"), frame.plan.effective.gpu_occlusion_culling);
    auto const& shadow_draws = captured.at("gpu_shadow_culling");
    EXPECT_EQ(shadow_draws.at("requested"), false);
    EXPECT_EQ(shadow_draws.at("effective"), false);
    EXPECT_EQ(shadow_draws.at("indirect_views"), 0U);
    EXPECT_GT(shadow_draws.at("direct_views").get<unsigned>(), 0U);
    EXPECT_EQ(shadow_draws.at("dirty_views"), shadow_draws.at("direct_views"));
    EXPECT_TRUE(captured.at("stages").at("culling").at("milliseconds").is_null());
}

TEST(RendererCaptureReportGpu, StationaryRoutePreservesSceneCamera) {
    using namespace tajs;
    test::TestDirectory temp;
    auto const          route = temp.path() / "route.json";
    std::ofstream(route) << "[null,null]";
    capture::CaptureOptions options{.input = test::lab_level("Cornell.tscene"),
                                    .capture_directory = temp.path(),
                                    .report_path = temp.path() / "report.json",
                                    .benchmark_sun = true,
                                    .width = 64,
                                    .height = 36,
                                    .output = renderer::Output::Lighting,
                                    .technique = renderer::Technique::Hard,
                                    .camera_entity = {},
                                    .camera_route = route};
    auto                    report = capture::capture_batch(options, test::shader_assets());
    // Distinct nonzero values catch swaps and stale endpoint residency in
    // both representations of the same captured publication.
    auto& first = report.scenes.at(0).captures.at(0);
    first.pages.requested = first.pages.resident = 3;
    first.pages.degraded = 2;
    first.pages.partial_pages = 1;
    first.pages.backing_denied = 7;
    first.route_sample.value().mesh_lod.paging = first.pages;
    // Both samples belong to the same pass. Preserve its identity through
    // overflow without publishing the wrapped counts as measured work.
    for (auto& frame : report.scenes.at(0).captures) {
        auto& sample = frame.route_sample.value();
        sample.ray_counter_stage = renderer::Stage::Visibility;
        auto& counts = sample.ray_counters;
        counts.instrumented = true;
        counts.status = diagnostics::Status::Valid;
        counts.overflow = &frame != &first;
        counts.values[0] = 0xffffffffU;
        counts.values[1] = 13;
        counts.values[22] = 7;
    }
    std::ostringstream stream;
    capture::write_capture_report(stream, report);
    auto const  data = document_json::Json::parse(stream.str());
    auto const& frames = data.at("scenes").at(0).at("captures");
    EXPECT_TRUE(data.at("benchmark_sun").get<bool>());
    EXPECT_TRUE(data.at("build").contains("commit"));
    EXPECT_TRUE(data.at("build").contains("dirty"));
    EXPECT_FALSE(data.at("scenes").at(0).at("mesh_payloads").empty());
    EXPECT_TRUE(data.at("scenes").at(0).at("texture_payloads").is_array());
    EXPECT_GT(frames.at(0).at("route_sample").at("geometry_updates").at("publications").get<unsigned>(), 0U);
    EXPECT_EQ(frames.at(1).at("route_sample").at("geometry_updates").at("publications").get<unsigned>(), 0U);
    ASSERT_EQ(frames.size(), 2U);
    for (unsigned i = 0; i < 2; ++i) {
        auto const& residency = frames.at(i).at("mesh_residency");
        auto const& sample = frames.at(i).at("route_sample").at("detail_pages");
        EXPECT_EQ(sample.at("backing_limit_bytes"), tajs::renderer::mesh_page_backing_limit);
        EXPECT_EQ(sample.at("backing_denied"), i == 0 ? 7 : 0);
        EXPECT_EQ(residency.at("partial_pages"), i ? 0U : 1U);
        EXPECT_EQ(residency.at("degraded"), i ? 0U : 2U);
        EXPECT_EQ(sample.at("partial_pages"), residency.at("partial_pages"));
        EXPECT_EQ(sample.at("degraded"), residency.at("degraded"));
        auto const& counted = frames.at(i).at("route_sample");
        EXPECT_EQ(counted.at("ray_counter_stage"), "visibility");
        EXPECT_TRUE(counted.at("ray_instrumented").get<bool>());
        if (i == 0) {
            EXPECT_EQ(counted.at("ray_queries"), 0x10000000cULL);
            EXPECT_EQ(counted.at("ray_any_hit_queries"), 13);
            EXPECT_EQ(counted.at("ray_blockers"), 7);
        } else {
            for (auto key : {"ray_queries", "ray_any_hit_queries", "ray_blockers"}) {
                EXPECT_TRUE(counted.at(key).is_null());
            }
        }
    }
    EXPECT_EQ(frames.at(0).at("camera"), frames.at(1).at("camera"));
    std::ofstream(route) << "[null,[0,0,0,0,0]]";
    EXPECT_THROW(static_cast<void>(capture::capture_batch(options, test::shader_assets())), std::invalid_argument);
}

TEST(RendererCaptureReportGpu, InteractivePublicationRequiresRouteAndReportsCooking) {
    using namespace tajs;
    test::TestDirectory     temp;
    capture::CaptureOptions options{.input = test::lab_level("Cornell.tscene"),
                                    .capture_directory = temp.path(),
                                    .report_path = temp.path() / "capture.json",
                                    .interactive_publication = true,
                                    .width = 64,
                                    .height = 36,
                                    .output = renderer::Output::Lighting,
                                    .technique = renderer::Technique::Off,
                                    .camera_entity = {}};
    EXPECT_THROW(static_cast<void>(capture::capture_batch(options, test::shader_assets())), std::invalid_argument);
    options.camera_route = temp.path() / "route.json";
    std::ofstream(options.camera_route) << "[[0,1.35,-5.9,0,0]]";
    std::ostringstream stream;
    capture::write_capture_report(stream, capture::capture_batch(options, test::shader_assets()));
    auto const scene = document_json::Json::parse(stream.str()).at("scenes").at(0);
    EXPECT_TRUE(scene.at("interactive_publication").get<bool>());
    EXPECT_EQ(scene.at("pending_at_publication"), 0U);
    EXPECT_GT(scene.at("publication_ms").get<double>(), 0.);
    EXPECT_EQ(scene.at("captures").at(0).at("route_sample").at("detail_pages").at("pending_sources"), 0U);
}

TEST(RendererCaptureReportGpu, CameraRouteDrawsOncePerPoseAndReadsBackOnlyTheEndpoint) {
    using namespace tajs;
    test::TestDirectory temp;
    auto const          route = temp.path() / "route.json";
    std::ofstream(route) << "[[0,1.35,-5.9,0,0],[0,1.35,-5.9,0,0],[0.5,1.35,-5.8,-0.1,0]]";
    auto const         report = capture::capture_batch({.input = test::lab_level("Cornell.tscene"),
                                                        .capture_directory = temp.path(),
                                                        .report_path = temp.path() / "capture.json",
                                                        .linear_capture = true,
                                                        .width = 64,
                                                        .height = 36,
                                                        .output = renderer::Output::Lighting,
                                                        .technique = renderer::Technique::Hard,
                                                        .camera_entity = {},
                                                        .camera_route = route},
                                                       test::shader_assets());
    std::ostringstream stream;
    capture::write_capture_report(stream, report);
    auto const data = document_json::Json::parse(stream.str());
    EXPECT_EQ(data.at("timing_scope"), "camera_route");
    auto const& frames = data.at("scenes").at(0).at("captures");
    ASSERT_EQ(frames.size(), 3U);
    std::uint64_t previous = 0, previous_frame = 0;
    for (auto const& frame : frames) {
        auto const& sample = frame.at("route_sample");
        auto const  frame_id = sample.at("frame_id").get<std::uint64_t>();
        EXPECT_GT(frame_id, previous_frame);
        previous_frame = frame_id;
        EXPECT_EQ(sample.at("adapter_luid"), frames.at(0).at("route_sample").at("adapter_luid"));
        EXPECT_EQ(frame.at("transport").at("effective"), "composable");
        EXPECT_EQ(frame.at("transport").at("reference_override"), false);
        EXPECT_EQ(frame.at("frame_generation_inputs").at("effective"), false);
        auto const submission = sample.at("submission_id").get<std::uint64_t>();
        EXPECT_GT(submission, previous);
        previous = submission;
        EXPECT_GE(sample.at("gpu_ms").get<double>(), 0.0);
        EXPECT_FALSE(sample.at("ray_instrumented").get<bool>());
        for (auto key : {"ray_counter_stage", "ray_queries", "ray_any_hit_queries", "ray_blockers"}) {
            EXPECT_TRUE(sample.at(key).is_null());
        }
        EXPECT_GT(sample.at("draw_wait_ms").get<double>(), 0.0);
        EXPECT_TRUE(frame.at("stages").at("lighting").at("executed").get<bool>());
        EXPECT_TRUE(frame.at("stages").at("sky").at("executed").get<bool>());
        EXPECT_GE(frame.at("stages").at("sky").at("milliseconds").get<double>(), 0.0);
        EXPECT_TRUE(frame.at("stages").at("reference").at("milliseconds").is_null());
    }
    EXPECT_EQ(frames.at(0).at("camera"), frames.at(1).at("camera"));
    EXPECT_EQ(frames.at(2).at("camera").at("position_m").at(0), 0.5);
    EXPECT_EQ(frames.at(2).at("linear_product"), "composited_scene_radiance");
    EXPECT_TRUE(frames.at(0).at("linear_product").is_null());
    EXPECT_TRUE(frames.at(1).at("linear_product").is_null());
    for (auto const* key : {"display", "linear"}) {
        EXPECT_TRUE(frames.at(0).at("artifacts").at(key).is_null());
        EXPECT_TRUE(frames.at(1).at("artifacts").at(key).is_null());
        EXPECT_FALSE(frames.at(2).at("artifacts").at(key).is_null());
    }

    // The final sample must belong to the moving camera. Probing earlier
    // draws changes route history and can disable their ordinary workloads.
    auto const         probe = capture::capture_batch({.input = test::lab_level("Cornell.tscene"),
                                                       .capture_directory = temp.path() / "probe",
                                                       .report_path = temp.path() / "probe.json",
                                                       .shadow_receiver = renderer::ShadowReceiverRequest{32, 18, 0},
                                                       .benchmark_sun = true,
                                                       .interactive_publication = true,
                                                       .width = 64,
                                                       .height = 36,
                                                       .output = renderer::Output::Lighting,
                                                       .technique = renderer::Technique::RayTraced,
                                                       .camera_entity = {},
                                                       .camera_route = route},
                                                      test::shader_assets());
    std::ostringstream diagnostics;
    capture::write_capture_report(diagnostics, probe);
    auto const replay = document_json::Json::parse(diagnostics.str()).at("scenes").at(0).at("captures");
    ASSERT_EQ(replay.size(), frames.size());
    for (unsigned i = 0; i < replay.size(); ++i) {
        EXPECT_EQ(replay.at(i).at("camera"), frames.at(i).at("camera"));
        EXPECT_EQ(replay.at(i).contains("shadow_receiver"), i + 1U == replay.size());
        EXPECT_EQ(probe.scenes.front().captures.at(i).plan.effective.shadow_receiver.has_value(), i + 1U == replay.size());
    }
    auto const& last = replay.at(2);
    auto const& sample = last.at("shadow_receiver");
    EXPECT_FALSE(last.at("route_sample").at("ray_instrumented").get<bool>());
    EXPECT_NE(last.at("route_sample").at("settings_identity"), replay.at(1).at("route_sample").at("settings_identity"));
    EXPECT_EQ(sample.at("frame"), last.at("route_sample").at("frame_id"));
    EXPECT_EQ(sample.at("scope"), "opaque_or_masked");
    EXPECT_EQ(sample.at("pixel").at(0), 32);
    EXPECT_EQ(sample.at("pixel").at(1), 18);
    EXPECT_EQ(sample.at("light_slot"), 0);
    EXPECT_EQ(sample.at("light_entity"), 1);
    EXPECT_FALSE(sample.at("receiver").is_null());
    EXPECT_EQ(sample.at("source"), "ray");
}
