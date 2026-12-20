#include "tests/support/benchmark_metrics.h"
#include "tests/support/benchmark_scenes.h"
#include "tests/support/graphics.h"
#include "tests/support/frame_measurement.h"
#include <iostream>
#include <bit>

#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/presentation/swap_chain.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "tajs_build_identity.h"

#include <algorithm>
#include <array>
#include <span>
#include <fstream>
#include <memory>
#include <optional>
#include <numeric>

namespace tajs::test::benchmark {
namespace {
using nlohmann::json;
using diagnostics::milliseconds;
using diagnostics::now;

// Uploads and scene recording share the direct queue. Account for all
// submitted lists using the existing fence-qualified envelope timestamps.
// Elapsed includes gaps. Covered is the union, even if intervals overlap.
void add_queue_metrics(json& row, std::span<diagnostics::Event const> events, std::uint64_t previous_fence,
                       graphics::SubmissionSnapshot const& last) {
    auto const hz = last.calibration.gpu_frequency;
    require(hz && last.fence_value > previous_fence, "Missing queue timestamp frequency or submission fence.");
    std::uint64_t first = 0, previous_begin = 0, latest = 0, covered = 0, summed = 0, lists = 0, id = 0;
    for (auto const& event : events) {
        if (event.kind != diagnostics::EventKind::GpuPass || event.payload[3] != last.queue_id ||
            std::string_view(event.label.data()) != "GPU.Submission.Envelope")
            continue;
        auto const [begin, end, frequency, queue] = event.payload;
        require(event.status == diagnostics::Status::Valid && frequency == hz && begin >= previous_begin && end >= begin &&
                    event.related_id > id,
                "Invalid, duplicate or out-of-order GPU submission.");
        if (!lists++)
            first = begin;
        previous_begin = begin;
        id = event.related_id;
        summed += end - begin;
        if (end > latest)
            covered += end - std::max(latest, begin);
        latest = std::max(latest, end);
        if (id == last.submission_id)
            row["gpu_ms"]["direct_list"] = double(end - begin) * 1000.0 / double(hz);
    }
    require(id == last.submission_id && lists == last.fence_value - previous_fence,
            "Incomplete queue timing. Every submitted list must have exactly one interval.");
    row["gpu_ms"]["frame"] = double(latest - first) * 1000.0 / double(hz);
    row["gpu_ms"]["covered"] = double(covered) * 1000.0 / double(hz);
    // Direct queue envelopes only. Three overlapping lists contribute two
    // redundant intervals. A gap does not imply the device was idle.
    row["gpu_ms"]["direct_list_overlap"] = double(summed - covered) * 1000.0 / double(hz);
    row["gpu_ms"]["direct_list_gap"] = double(latest - first - covered) * 1000.0 / double(hz);
    row["counters"]["direct_submissions"] = lists;
}

TEST(RendererBenchmark, QueueIntervalsCountOverlapOnceAndRejectGapsInEvidence) {
    std::array<diagnostics::Event, 3> events{};
    for (unsigned i = 0; i < events.size(); ++i) {
        auto& event = events[i];
        event = diagnostics::make_event(diagnostics::EventKind::GpuPass, diagnostics::Category::Render, "GPU.Submission.Envelope");
        event.related_id = 51 + i;
        event.payload = {10, 20, 1000, 7};
    }
    events[1].payload = {15, 24, 1000, 7};
    events[2].payload = {30, 39, 1000, 7};
    graphics::SubmissionSnapshot last;
    last.queue_id = 7;
    last.submission_id = 53;
    last.fence_value = 11;
    last.calibration.gpu_frequency = 1000;
    json row;
    add_queue_metrics(row, events, 8, last);
    EXPECT_EQ(row["gpu_ms"]["frame"], 29);
    EXPECT_EQ(row["gpu_ms"]["covered"], 23);
    EXPECT_EQ(row["gpu_ms"]["direct_list_overlap"], 5);
    EXPECT_EQ(row["gpu_ms"]["direct_list_gap"], 6);
    EXPECT_EQ(row["gpu_ms"]["direct_list"], 9);
    EXPECT_THROW(add_queue_metrics(row, std::span(events).subspan(1), 8, last), std::runtime_error);
    events[1].status = diagnostics::Status::Error;
    EXPECT_THROW(add_queue_metrics(row, events, 8, last), std::runtime_error);
}

TEST(RendererBenchmark, RejectsStaleBackgroundAndMissingPrimitiveCenter) {
    auto const            fixture = make_fixture("geo-sphere");
    platform::LinearImage image{16, 16, std::vector<float>(16 * 16 * 4)};
    for (unsigned y = 5; y < 11; ++y)
        for (unsigned x = 5; x < 11; ++x)
            image.pixels[4 * (y * 16 + x)] = 1;
    image.pixels[4 * (8 * 16 + 8)] = 0;
    EXPECT_THROW(verify(fixture, image), std::runtime_error);
    image.pixels[4 * (8 * 16 + 8)] = 1;
    EXPECT_NO_THROW(verify(fixture, image));
    image.pixels[1] = 1;
    EXPECT_THROW(verify(fixture, image), std::runtime_error);
}

TEST(RendererBenchmark, RejectsIncorrectCubeDepthWithinCorrectSilhouette) {
    auto const            fixture = make_fixture("geo-cube-z");
    platform::LinearImage image{16, 16, std::vector<float>(16 * 16 * 4, 1.F)};
    auto const&           camera = fixture.world.camera;
    auto const            depth = (1.F - camera.near_distance_m / 1.5F) / (1.F - camera.near_distance_m / camera.far_distance_m);
    for (unsigned y = 2; y < 14; ++y)
        for (unsigned x = 2; x < 14; ++x)
            std::fill_n(image.pixels.data() + 4 * (y * 16 + x), 3, depth);
    EXPECT_NO_THROW(verify(fixture, image));
    std::fill_n(image.pixels.data() + 4 * (8 * 16 + 8), 3, .25F);
    EXPECT_THROW(verify(fixture, image), std::runtime_error);
}

TEST(RendererBenchmark, RejectsMissingDirectLobesAndUnoccludedShadow) {
    auto const combined = normal_incidence_radiance(8, true, true);
    EXPECT_NO_THROW(verify_direct_radiance(combined, combined));
    EXPECT_THROW(verify_direct_radiance(normal_incidence_radiance(8, true, false), combined), std::runtime_error);
    EXPECT_THROW(verify_direct_radiance(normal_incidence_radiance(8, false, true), combined), std::runtime_error);
    EXPECT_NO_THROW(verify_hard_shadow((std::array{.02, .4})));
    EXPECT_THROW(verify_hard_shadow((std::array{.4, .4})), std::runtime_error);
    EXPECT_THROW(verify_hard_shadow((std::array{0., 0.})), std::runtime_error);
}

TEST(RendererBenchmark, RejectsEmissiveOnlyDirectEndpoint) {
    auto const            fixture = make_fixture("direct-1080");
    constexpr unsigned    width = 32, height = 18;
    platform::LinearImage image{width, height, std::vector<float>(width * height * 4, .1F)};
    EXPECT_NO_THROW(verify(fixture, image));
    std::ranges::fill(image.pixels, 0.F);
    image.pixels[4U * (height / 2 * width + width / 2)] = 1.F;
    EXPECT_THROW(verify(fixture, image), std::runtime_error);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 9; x < 23; ++x) {
            image.pixels[4U * (y * width + x)] = 3.F;
        }
    }
    EXPECT_THROW(verify(fixture, image), std::runtime_error);
}

TEST(RendererBenchmark, RejectsReliefDepthShiftAndCoverageHole) {
    auto fixture = make_fixture("geo-relief-route-resident-z");
    pose(fixture, 0);
    auto const&           camera = fixture.world.camera;
    constexpr unsigned    width = 32, height = 18;
    platform::LinearImage image{width, height, std::vector<float>(width * height * 4)};
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            double const distance = relief_probe_depth_m(x, y, width, height, camera);
            auto const   z = float((1 - camera.near_distance_m / distance) / (1 - double(camera.near_distance_m) / camera.far_distance_m));
            std::fill_n(image.pixels.data() + 4U * (y * width + x), 3, z);
        }
    }
    EXPECT_NO_THROW(verify(fixture, image));
    auto* const probe = image.pixels.data() + 4U * (height / 2 * width + width / 2);
    std::fill_n(probe, 3, .5F);
    EXPECT_THROW(verify(fixture, image), std::runtime_error);
    std::fill_n(probe, 3, 1.F);
    EXPECT_THROW(verify(fixture, image), std::runtime_error);
}

json direct_control(renderer::Renderer& viewer, bool split) {
    using namespace renderer;
    constexpr unsigned width = 321, height = 181;
    viewer.resize(width, height);
    FrameOptions frame = make_fixture("directional").frame;
    frame.split_material_resolve = split;
    frame.surface_emission = false;
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto& receiver = world.sections.emplace_back(test::section(1));
    receiver.material.base_color = {.125F, .5F, .875F};
    receiver.material.metallic = 0;
    receiver.material.roughness = .5F;
    receiver.material.index_of_refraction = 1.5F;
    receiver.material.specular_factor = 1;
    auto& light = world.lights.front();
    light.entity = 2;
    light.properties.direction = {0, 0, -1};
    light.properties.shadows = false;
    light.properties.color = {1, 1, 1};
    light.properties.intensity = 8;
    light.properties.range = 10;
    light.properties.inner_degrees = 30;
    light.properties.outer_degrees = 60;
    test::publish(viewer, world, false);

    auto const draw = [&](scene::Camera const& camera, FrameOptions const& options) {
        viewer.draw(camera, options);
        auto const& plan = viewer.frame_plan();
        require(plan.available() && plan.primary.effective == FrameProvider::HardwareRaster && plan.effective.visibility_buffer() &&
                    plan.effective.split_material_resolve == split && plan.executes(Stage::Lighting),
                "Direct control did not execute the selected raster and material paths.");
        auto image = viewer.capture_linear(Output::Lighting);
        require(image.width == width && image.height == height && image.pixels.size() == 4U * width * height,
                "Missing direct control readback.");
        return image;
    };

    json       samples = json::object();
    auto const record = [&](std::string_view name, double illuminance) {
        auto const     image = draw(world.camera, frame);
        auto const*    pixel = image.pixels.data() + 4U * (height / 2 * width + width / 2);
        Radiance const actual{pixel[0], pixel[1], pixel[2]};
        auto const     expected = normal_incidence_radiance(illuminance, frame.direct_diffuse, frame.direct_specular);
        verify_direct_radiance(actual, expected);
        samples[std::string(name)] = {{"actual", actual}, {"expected", expected}};
    };
    frame.direct_specular = false;
    record("directional_diffuse", 8);
    frame.direct_diffuse = false;
    frame.direct_specular = true;
    record("directional_specular", 8);
    frame.direct_diffuse = true;
    record("directional_combined", 8);

    // The box's front surface at z=-.5 is 2 m down the spotlight's axis.
    light.kind = scene::LightKind::Spot;
    light.position = {0, 0, -2.5F};
    light.properties.direction = {0, 0, 1};
    test::publish(viewer, world, false);
    record("spot_combined", 2);

    auto shadow = make_fixture("shadow-static");
    shadow.frame.split_material_resolve = split;
    test::publish(viewer, shadow.world, false);
    auto const regions = hard_shadow_regions(draw(shadow.world.camera, shadow.frame), shadow.world.sections.at(1).transform._41);
    verify_hard_shadow(regions);
    return {{"material_resolve", split ? "split" : "fused"},
            {"extent", {width, height}},
            {"normal_incidence", samples},
            {"hard_shadow", {{"occluded", regions[0]}, {"exposed", regions[1]}, {"maximum_ratio", .25}}}};
}

struct Collection {
    graphics::GraphicsDiagnosticsOptions previous = graphics::graphics_diagnostics_options();
    explicit Collection(bool diagnostic) {
        auto options = previous;
        options.gpu_timestamps = true;
        options.ray_counters = diagnostic;
        options.submission_counters = diagnostic;
        options.detailed_gpu = diagnostic;
        graphics::configure_graphics_diagnostics(options);
    }
    ~Collection() { graphics::configure_graphics_diagnostics(previous); }
};

struct Request {
    std::string name;
    unsigned    width, height, warmup, frames;
    bool        diagnostic;
    std::string geometry = "fixture";
    std::string culling = "fixture";
    unsigned    instances = 0;
};

Request load(bool present) {
    auto const& root = runtime_options().artifacts;
    auto const  path = root / "benchmark-input.json";
    if (root.empty() || !std::filesystem::exists(path))
        return {present ? "clear" : "directional", 320, 180, 2, 3, false};
    auto const data = json::parse(std::ifstream(path));
    Request    request{data.at("fixture").get<std::string>(),
                       data.at("width").get<unsigned>(),
                       data.at("height").get<unsigned>(),
                       data.at("warmup").get<unsigned>(),
                       data.at("frames").get<unsigned>(),
                       data.at("diagnostic").get<bool>(),
                       data.value("geometry_policy", std::string("fixture")),
                       data.value("geometry_culling", std::string("fixture")),
                       data.value("geometry_instances", 0U)};
    require(!request.instances || request.name == "geo-grid" || request.name == "geo-overlap" || request.name == "geo-occluded" ||
                request.name == "geo-partial" || request.name == "geo-occlusion-route",
            "Instance counts require grid or overlap.");
    require(request.instances <= 131072U && (request.name != "geo-occlusion-route" || request.instances != 1),
            "Invalid fixture instance count.");
    require(request.culling == "fixture" ||
                (request.name.starts_with("geo-") && (request.culling == "off" || !request.name.ends_with("-z")) &&
                 ((request.culling == "off" && request.geometry != "gpu") || request.culling == "frustum" || request.culling == "history" ||
                  request.culling == "ordered")),
            "Invalid geometry culling trial.");
    require(data.at("schema") == 1 && data.at("present") == present, "Benchmark request version or presentation mode mismatch.");
    require(request.width && request.height && request.width <= 8192 && request.height <= 8192 && request.warmup <= 10000 &&
                request.frames && request.frames <= 10000,
            "Invalid benchmark dimensions or frame counts.");
    require((request.name == "clear" && present) || std::ranges::find(names, request.name) != names.end() ||
                !geometry_name(request.name).empty(),
            "Unknown renderer benchmark.");
    require(request.geometry == "fixture" || ((request.geometry == "source" || request.geometry == "gpu") && request.name != "clear"),
            "Unsupported geometry policy.");
    return request;
}

// Check the completed submission, including the cold publication. A disabled
// setting alone cannot prove its provider stayed idle.
void verify_geometry_work(renderer::CompletedRenderFrame const& frame, bool depth, bool upload, bool published, json& counters) {
    using namespace renderer;
    using P = FrameProduct;
    auto const& plan = frame.plan;
    auto const  visible = plan.executes(Stage::Culling) ? P::VisibleInstances : P::None;
    auto const  coverage = depth ? P::CameraDepth : P::CameraDepth | P::PrimitiveVisibility;
    auto const  output = depth ? P::CameraDepth : P::SurfaceId;
    auto const  prediction = plan.effective.depth_prediction;
    bool const  predicted = prediction != DepthPrediction::Off;
    bool const  hiz = plan.effective.gpu_occlusion_culling;
    auto const  allowed = P::RasterScene | visible | coverage | output | P::DisplayImage |
                          (hiz ? P::DepthPyramid | P::OcclusionVisibleInstances : P::None) | (predicted ? P::PredictedDepth : P::None) |
                          (prediction == DepthPrediction::Enabled ? P::PreviousDepthPyramid : P::None);
    for (unsigned i = 0; i < static_cast<unsigned>(Stage::Count); ++i) {
        auto const  stage = static_cast<Stage>(i);
        auto const& pass = plan.pass(stage);
        auto const  expected = stage == Stage::Culling                   ? visible
                               : stage == Stage::DepthPrepass            ? (predicted ? P::PredictedDepth : coverage)
                               : stage == Stage::DepthPyramid && hiz     ? P::DepthPyramid
                               : stage == Stage::OcclusionCulling && hiz ? P::OcclusionVisibleInstances | (predicted ? coverage : P::None)
                               : stage == Stage::Surface && !depth       ? P::SurfaceId
                               : stage == Stage::Preview                 ? P::DisplayImage
                                                                         : P::None;
        require(pass.required == (expected != P::None) && pass.execute == pass.required && pass.writes == expected &&
                    includes(allowed, pass.reads),
                std::format("Unexpected geometry pass or dependency: {}", stages[i].key));
    }
    require(plan.pass(Stage::Preview).reads == output && plan.availability.ray_scene != RaySceneStatus::Populated,
            "Unrelated preview or ray geometry dependency.");
    auto const& u = frame.workload.uploads;
    auto const& atlas = frame.workload.detail_pages.visibility;
    // Upload statistics describe the latest publication and persist on reused frames.
    counters["scene_revision"] = frame.scene_revision;
    unsigned const uploads = published ? u.texture_uploads : 0U;
    counters["texture_uploads"] = uploads;
    require(uploads == unsigned(upload),
            std::format("Expected {} coverage uploads, got {} at revision {}", unsigned(upload), uploads, frame.scene_revision));
    counters["visibility_atlas_payload_bytes"] = atlas.payload_bytes;
    counters["visibility_atlas_header_bytes"] = atlas.header_bytes;
    counters["ray_atlas_meshes"] = u.ray_atlas_meshes;
    counters["ray_gpu_dispatches"] = u.ray_gpu_dispatches;
    require(!atlas.payload_bytes && !atlas.header_bytes && !atlas.resident_views && !u.ray_atlas_meshes && !u.ray_gpu_dispatches &&
                !u.ray_node_upload_bytes && !u.ray_blas_uploaded && !u.ray_tlas_rebuilt && !u.ray_tlas_refitted && !u.ray_blas_builds &&
                !u.ray_blas_refits && !u.ray_static_atlas_uploaded && !u.ray_deformed_atlas_uploaded,
            "Unexpected geometry-only publication.");
}

// A fresh test process owns one device, one view and one repeat. Drain the queue
// before inspecting the matching completion. No PFM or query readback is timed.
void run(bool present) {
    auto const       request = load(present);
    TestDirectory    output;
    Collection       collection(request.diagnostic);
    auto const       start = now();
    graphics::Device device(validation());
    if (!device.timestamp_frequency())
        GTEST_SKIP() << "Direct queue timestamps unavailable.";
    auto const                           device_ready = now();
    std::optional<platform::Window>      window;
    std::unique_ptr<graphics::SwapChain> surface;
    if (present) {
        window.emplace(nullptr, nullptr, SIZE{static_cast<LONG>(request.width), static_cast<LONG>(request.height)},
                       platform::Window::Style::Borderless);
        window->set_quit_on_destroy(false);
        window->title(L"TajsRenderer benchmark");
        window->show(false);
        surface = device.create_presentation_surface(window->handle());
        require(!surface->needs_resize(request.width, request.height), "Unexpected benchmark surface dimensions.");
    }
    auto const                          surface_ready = now();
    std::optional<Fixture>              fixture;
    std::optional<renderer::Renderer>   viewer;
    std::optional<DiagnosticPrimitives> statistics;
    bool const                          relief_route = request.name.starts_with("geo-relief-route");
    bool const                          resident_relief = resident_relief_fixture(request.name);
    unsigned const                      relief_budget = resident_relief ? relief_resident_budget_kib : relief_pressure_budget_kib;
    if (request.name != "clear") {
        fixture.emplace(make_fixture(request.name, request.instances));
        if (request.culling != "fixture") {
            auto& frame = fixture->frame;
            frame.gpu_frustum_culling = request.culling != "off";
            frame.gpu_occlusion_culling = request.culling == "history" || request.culling == "ordered";
            frame.depth_prediction = request.culling == "ordered"   ? renderer::DepthPrediction::OrderedPrefix
                                     : request.culling == "history" ? renderer::DepthPrediction::Enabled
                                                                    : renderer::DepthPrediction::Off;
        }
        if (request.geometry != "fixture") {
            auto& frame = fixture->frame;
            require(frame.primary_visibility == scene::PrimaryVisibility::Raster && frame.output != renderer::Output::PathReference,
                    "Geometry trials require raster visibility.");
            frame.gpu_frustum_culling = request.culling != "off";
            frame.gpu_geometry = request.geometry == "gpu";
            frame.mesh_cluster_culling = frame.gpu_geometry;
            // One complete GPU subtree exceeds the ordinary 16 KiB streaming
            // budget. Increase density identically on both sides of this trial.
            if (request.name == "streaming") {
                fixture->world.sections.front().mesh = route::panel(128);
                frame.mesh_page_budget_kib = 256;
            }
            if (relief_route) {
                frame.mesh_page_budget_kib = relief_budget;
                frame.static_mesh_lod_error_pixels = .5F;
            }
            if (!frame.gpu_geometry) {
                frame.mesh_page_budget_kib = 0;
                frame.static_mesh_lod_error_pixels = 0;
            } else if (!frame.mesh_page_budget_kib) {
                frame.mesh_page_budget_kib = 32768;
                frame.static_mesh_lod_error_pixels = .5F;
            }
        }
        viewer.emplace(device, shader_assets());
        viewer->resize(request.width, request.height);
        if (request.diagnostic)
            statistics.emplace(device);
    }
    device.wait_idle();
    auto const ready = now();
    json       report{{"schema", 1},
                      {"fixture", request.name},
                      {"geometry_policy", request.geometry},
                      {"geometry_culling", request.culling},
                      {"geometry_instances", request.instances},
                      {"diagnostic", request.diagnostic},
                      {"present", present},
                      {"configuration", TAJS_BENCH_CONFIG},
                      {"compiler", TAJS_BENCH_COMPILER},
#ifdef TAJS_SOURCE_REVISION
                {"source_build", {{"commit", TAJS_SOURCE_REVISION}, {"dirty", std::string_view(TAJS_SOURCE_DIRTY) == "true"}}},
#else
                {"source_build", {{"commit", nullptr}, {"dirty", nullptr}}},
#endif
                {"setup_ms",
                 {{"device", milliseconds(start, device_ready)},
                  {"surface", milliseconds(device_ready, surface_ready)},
                  {"fixture_and_renderer", milliseconds(surface_ready, ready)},
                  {"total", milliseconds(start, ready)}}},
                {"hardware", hardware(device)},
                {"frames", json::array()},
                {"settings", json::array()}};
    if (resident_relief || request.name == "geo-relief-route" || request.name == "geo-relief-route-z") {
        auto const& camera = fixture->world.camera;
        report["relief_projection"] = {{"near_m", camera.near_distance_m},
                                       {"far_m", camera.far_distance_m},
                                       {"depth_limit_m", relief_depth_error_limit_m(request.height, camera)}};
    }
    bool const changing = fixture && fixture->changing;
    if (changing)
        require(request.frames % period == 0 && request.warmup % period == 0, "Changing routes require complete cycles.");
    bool           streamed = false;
    bool           caster_redrawn = false;
    std::uint64_t  last_revision = 0;
    unsigned const first = 2U + request.warmup;
    unsigned const count = first + request.frames;
    for (unsigned i = 0; i < count; ++i) {
        SCOPED_TRACE(i);
        if (window)
            require(window->poll(), "The benchmark window closed.");
        bool const                 measured = i >= first;
        auto const                 index = changing && i >= 2 ? (measured ? i - first : i - 2U) % period : 0U;
        auto const                 prior = device.last_submission();
        auto const                 cut = diagnostics::recorder().publication_cut();
        renderer::SceneUploadStats publication{};
        auto const                 begin = now();
        if (fixture) {
            if (changing && i >= 2) {
                pose(*fixture, index);
                if (request.name == "streaming" && request.geometry != "fixture") {
                    // Cross the dense panel in both directions. The original
                    // short route can keep the same subtree in view throughout.
                    constexpr std::array<float, 6> travel{-6.F, -3.F, 0.F, 6.F, 3.F, 0.F};
                    fixture->world.camera.position.x = travel[(index % period) / 2];
                    fixture->world.camera.yaw = 0;
                }
                if (request.name != "shadow-moving" && fixture->name != "geo-grid-motion" &&
                    !scene::animated_geometry_fixture(fixture->name))
                    viewer->camera_moved();
            }
            if (!i && request.geometry != "fixture" && (request.name == "streaming" || relief_route))
                viewer->set_capture_world(fixture->world, std::span(&fixture->frame, 1));
            else if (!i || (changing && i >= 2 && request.name != "streaming" && !relief_route && fixture->name != "geo-occlusion-route"))
                publication = viewer->set_interactive_world(fixture->world, fixture->frame);
            viewer->prepare(fixture->world.camera, fixture->frame);
        }
        auto const prepared = now();
        auto&      list = device.begin();
        auto const acquired = now();
        try {
            if (viewer) {
                if (statistics)
                    statistics->begin(list);
                viewer->record(fixture->world.camera, fixture->frame);
                if (statistics)
                    statistics->end(list);
                if (surface) {
                    auto const preview = viewer->preview_texture();
                    require(preview.resource && preview.width == request.width && preview.height == request.height,
                            "Missing presentation source.");
                    device.copy_to_back_buffer(*surface, *preview.resource);
                }
            } else {
                constexpr float clear[]{0.F, 0.F, 0.F, 1.F};
                auto const      target = device.begin_back_buffer(*surface);
                list.ClearRenderTargetView(target, clear, 0, nullptr);
                device.end_back_buffer();
            }
        } catch (...) {
            device.cancel_recording();
            throw;
        }
        auto const recorded = now();
        if (surface)
            device.submit(*surface, false, false);
        else
            device.submit(false);
        auto const submitted = now();
        auto const submission = device.last_submission_snapshot();
        device.wait_idle();
        auto const finished = now();
        device.collect_diagnostics();
        double present_ms = 0;
        if (surface) {
            auto const& call = surface->last_present_record();
            auto const  generation = surface->frame_generation_status();
            require(!generation.active && generation.generated_frames == 0, "Generated frames cannot enter the benchmark.");
            report["present_proxy"] = call.proxy;
            require(call.result == S_OK && call.submission_id == submission.submission_id,
                    std::format("Unexpected Present result {} or submission {} (expected {}).", call.result, call.submission_id,
                                submission.submission_id));
            present_ms = milliseconds(call.begin, call.end);
        }
        auto const snapshot = diagnostics::recorder().snapshot(cut.event_sequence, cut.frame_sequence);
        json       row;
        if (viewer) {
            viewer->collect_diagnostics();
            auto const frame = viewer->latest_completed_frame();
            require(frame && frame->frame_id == viewer->last_recorded_frame_id() && frame->submission_id == submission.submission_id &&
                        frame->plan.available() && !frame->plan.effective.frame_generation,
                    "Missing or unrelated source frame.");
            bool const software = fixture->frame.output == renderer::Output::PathReference || fixture->frame.software_primary();
            require(frame->plan.primary.effective ==
                        (software ? renderer::FrameProvider::SoftwarePrimary : renderer::FrameProvider::HardwareRaster),
                    "Unexpected benchmark primary visibility provider.");
            if (request.name.ends_with("-depth")) {
                require(frame->plan.effective.depth_prediction == renderer::DepthPrediction::OrderedPrefix &&
                            frame->plan.executes(renderer::Stage::Culling) && frame->plan.executes(renderer::Stage::DepthPrepass) &&
                            frame->plan.executes(renderer::Stage::DepthPyramid) && frame->plan.executes(renderer::Stage::OcclusionCulling),
                        "Missing ordered Hi-Z work.");
            }
            if (fixture->frame.light_selection == renderer::AnalyticLightSelection::ReceiverClusters)
                require(frame->plan.executes(renderer::Stage::ReceiverLights), "Receiver lists unavailable.");
            auto const& pages = frame->workload.detail_pages;
            streamed |= measured && pages.loads && pages.staging_bytes;
            caster_redrawn |= measured && frame->plan.executes(renderer::Stage::Shadow);
            row = metrics(*viewer, request.diagnostic);
            if (request.name.starts_with("geo-")) {
                auto const& effective = frame->plan.effective;
                auto const  expected = request.culling == "ordered"             ? renderer::DepthPrediction::OrderedPrefix
                                       : request.culling == "history" && i != 0 ? renderer::DepthPrediction::Enabled
                                                                                : renderer::DepthPrediction::Off;
                require(effective.gpu_frustum_culling == (request.culling != "off") &&
                            frame->plan.executes(renderer::Stage::Culling) == effective.gpu_frustum_culling &&
                            effective.depth_prediction == expected &&
                            effective.gpu_occlusion_culling == (request.culling == "ordered" || request.culling == "history"),
                        "Unexpected geometry culling method.");
                if (request.culling == "off")
                    require(!effective.gpu_geometry && !effective.mesh_cluster_culling && !effective.mesh_page_budget_kib &&
                                effective.static_mesh_lod_error_pixels == 0,
                            "Full-detail control unexpectedly enabled mesh selection.");
                verify_geometry_work(*frame, request.name.ends_with("-z"),
                                     i == 0 && (request.name == "geo-cutout" || request.name == "geo-cutout-z"),
                                     !i || frame->scene_revision != last_revision, row["counters"]);
            }
            last_revision = frame->scene_revision;
            if (statistics)
                row["counters"].update(statistics->read());
            auto& decisions = report["settings"];
            if (i == 0 || report["frames"].back().at("settings_id") != frame->render_settings_identity) {
                decisions.push_back(settings(*frame));
            }
            if (fixture->name == "geo-grid-motion") {
                row["counters"]["grid_instance_bytes"] = publication.instance_bytes;
                if (measured) {
                    require(publication.instance_bytes == 3 * sizeof(renderer::InstanceData),
                            "Sparse grid must upload exactly three rows.");
                    require(!publication.mesh_uploads && !publication.texture_uploads, "Unexpected static grid resource upload.");
                }
            }
            row["counters"]["authored_sections"] = fixture->world.sections.size();
            row["counters"]["detail_page_patch"] = unsigned(pages.preparation.page_patch);
            row["cpu_ms"]["detail_select"] = pages.preparation.select_ms;
            row["cpu_ms"]["detail_assemble"] = pages.preparation.assemble_ms;
            row["cpu_ms"]["detail_publish"] = pages.preparation.publish_ms;
            row["counters"]["detail_page_loads"] = pages.loads;
            row["counters"]["detail_recycled_buffers"] = pages.recycled_buffers;
            row["counters"]["detail_spare_bytes"] = pages.spare_bytes;
            row["counters"]["detail_live_reuses"] = pages.live_reuses;
            row["counters"]["detail_cook_hits"] = pages.cook_hits;
            row["counters"]["detail_cached_payload_bytes"] = pages.cached_payload_bytes;
            row["counters"]["detail_page_staging_bytes"] = pages.staging_bytes;
            row["counters"]["detail_pages_resident"] = pages.resident;
            row["counters"]["detail_pages_requested"] = pages.requested;
            row["counters"]["detail_pages_partial"] = pages.partial_pages;
            row["counters"]["detail_pages_degraded"] = pages.degraded;
            require(pages.partial_pages <= pages.degraded && pages.degraded <= pages.resident && (!pages.fully_resident || !pages.degraded),
                    "Inconsistent partial, degraded or fully resident page counts.");
            row["counters"]["detail_resident_bytes"] = pages.resident_bytes;
            row["counters"]["detail_fallback_bytes"] = pages.fallback_bytes;
            row["counters"]["detail_committed_bytes"] = pages.committed_bytes;
            row["counters"]["detail_pinned_bytes"] = pages.pinned_bytes;
            row["counters"]["detail_ancestor_bytes"] = pages.ancestor_bytes;
            row["counters"]["detail_allocation_slack_bytes"] = pages.allocation_slack_bytes;
            if (pages.committed_bytes) {
                require(pages.committed_bytes == pages.pinned_bytes + pages.resident_bytes + pages.allocation_slack_bytes,
                        "Page allocation accounting mismatch.");
                require(pages.ancestor_bytes <= pages.pinned_bytes + pages.resident_bytes, "Ancestor ranges exceed page payload.");
            }
            row["counters"]["detail_peak_bytes"] = pages.peak_bytes;
            row["counters"]["detail_over_budget"] = pages.over_budget;
            row["counters"]["detail_unmet_pages"] = pages.unmet_pages;
            row["counters"]["detail_recovered_sections"] = pages.routing.recovered;
            row["counters"]["detail_recovery_growth_bytes"] = pages.recovery_growth_bytes;
            if (relief_route) {
                row["counters"]["detail_fully_resident"] = unsigned(pages.fully_resident);
                row["counters"]["detail_pending_sources"] = pages.pending_sources;
                row["counters"]["detail_page_rows"] = pages.page_rows;
                row["detail_upload_ranges"] = json::array();
                for (auto const& upload : viewer->mesh_page_uploads())
                    row["detail_upload_ranges"].push_back({upload.source, upload.group, upload.level, upload.bytes});
                if (request.geometry == "gpu") {
                    require(pages.resident_bytes <= relief_budget * 1024U, "Relief detail exceeded its residency budget.");
                    if (resident_relief && measured)
                        require(pages.fully_resident && pages.resident >= 2 && !pages.staging_bytes && !pages.loads && !pages.uploads &&
                                    !pages.preparation.page_patch && !pages.pending_sources,
                                "Resident relief requires at least two unchanged, fully resident pages throughout measurement.");
                }
            }
            row["counters"]["authored_lights"] = fixture->world.lights.size();
            row["counters"]["authored_triangles"] =
                std::accumulate(fixture->world.sections.begin(), fixture->world.sections.end(), std::size_t{},
                                [](std::size_t count, auto const& section) { return count + section.mesh->indices.size() / 3; });
            if (request.diagnostic && frame->plan.has_camera_depth())
                require(row["counters"].at("ia_primitives").get<std::uint64_t>() > 0, "Missing diagnostic pipeline statistics.");
            if (frame->plan.integrates_paths()) {
                require(frame->path_phase_count == 1U && frame->path_samples_generated == 1U,
                        "Use a reference resolution that completes one full path sample per submission.");
                row["path_samples"] = frame->path_samples_total;
            }
            row["settings_index"] = decisions.size() - 1;
            auto const& camera = frame->camera;
            row["camera"] = {camera.position.x, camera.position.y, camera.position.z, camera.yaw, camera.pitch};
        } else {
            row = {{"render_size", {request.width, request.height}},
                   {"output_size", {request.width, request.height}},
                   {"counters", {{"draws", 0}}},
                   {"gpu_ms", json::object()}};
        }
        row["phase"] = i == 0 ? "cold" : i == 1 ? "warm" : !measured ? "warmup" : changing ? "changing" : "steady";
        row["pose"] = index;
        row["generated"] = false;
        row["submission_id"] = submission.submission_id;
        add_queue_metrics(row, snapshot.events, prior, submission);
        row["memory_bytes"] = memory(device);
        row["cpu_ms"].update(json{{"frame", milliseconds(begin, finished)},
                                  {"prepare", milliseconds(begin, prepared)},
                                  {"acquire", milliseconds(prepared, acquired)},
                                  {"record", milliseconds(acquired, recorded)},
                                  {"submit", milliseconds(recorded, submitted) - present_ms},
                                  {"synchronize", milliseconds(submitted, finished)}});
        if (surface)
            row["cpu_ms"]["present"] = present_ms;
        report["frames"].push_back(std::move(row));
        if (viewer && (i + 1 == count || (request.diagnostic && changing && measured && count - i <= period))) {
            auto const image = viewer->capture_linear(fixture->frame.output);
            verify(*fixture, image);
            platform::write_pfm(output.path() / (i + 1 == count ? "final.pfm" : std::format("pose-{}.pfm", index)), image);
            if (request.diagnostic && resident_relief && !request.name.ends_with("-z")) {
                auto const trace = viewer->capture_geometry_trace();
                auto&      page_rows = report["frames"].back()["relief_page_rows"] = json::array();
                for (auto const& item : trace.rows)
                    page_rows.push_back({{"entity", item.key.entity},
                                         {"page", item.key.page},
                                         {"lod", item.lod},
                                         {"backing", unsigned(item.residency)},
                                         {"geometry", item.geometry_hash},
                                         {"winning_pixels", item.winning_pixels}});
            }
        }
    }
    if (request.diagnostic && direct_qualification_fixture(request.name))
        report["direct_control"] = direct_control(*viewer, fixture->frame.split_material_resolve);
    require(request.name != "streaming" || (request.geometry == "source" ? !streamed : streamed),
            "Unexpected mesh streaming activity for the selected geometry policy.");
    require(request.name != "shadow-moving" || caster_redrawn, "Moving caster failed to invalidate shadows.");
    std::ofstream file(output.path() / "samples.json");
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file << report.dump() << '\n';
    file.close();
}
// Keep the full count ladder on one fixed receiver. The other rows change
// one workload axis at a time, with readback outside the timestamp window.
void light_scaling(bool direct_only) {
    using namespace renderer;
    graphics::Device device(validation());
    if (!device.timestamp_frequency())
        GTEST_SKIP() << "Direct queue timestamps unavailable.";
    Renderer view(device, shader_assets());
    view.resize(direct_only ? 1920U : 1280U, direct_only ? 1080U : 720U);
    using enum scene::LightKind;
    auto run = [&](scene::LightKind kind, unsigned count, std::string_view variant, Technique technique = Technique::Off,
                   bool shadows = false) {
        bool const moving = variant == "moving";
        bool const caster = moving || variant == "static" || variant == "shadowless" || variant.starts_with("camera-");
        auto  fixture = make_fixture(caster ? "shadow-moving" : variant == "layered" ? "layered" : variant == "small" ? "coverage" : "pbr");
        auto& world = fixture.world;
        auto& frame = fixture.frame;
        world.lights.clear();
        if (variant.starts_with("camera-")) {
            world.camera.position.z = variant == "camera-near" ? -1.6F : -8.F;
            world.camera.projection_kind = scene::CameraProjection::Perspective;
        }
        frame.technique = technique;
        bool const lists = variant.ends_with("-lists");
        if (lists)
            frame.light_selection = AnalyticLightSelection::ReceiverClusters;
        for (unsigned i = 0; i < count; ++i) {
            auto& light = world.lights.emplace_back();
            light.entity = 10 + i;
            light.kind = kind;
            light.properties.direction = kind == Spot ? DirectX::XMFLOAT3{0, 0, 1} : DirectX::XMFLOAT3{0, 0, -1};
            light.properties.shadows = shadows;
            light.properties.intensity = 1;
            light.properties.range = variant == "broad" || variant.starts_with("range-") ? 8.F : 1.55F;
            float spacing = variant.starts_with("spread") ? .9F : .035F;
            light.position = {variant == "miss" || (variant == "one-hit" && i) ? 8.F : spacing * (float(i % 8) - 3.5F),
                              spacing * (float(i / 8) - 1.5F),
                              variant == "range-near"  ? -.35F
                              : variant == "range-far" ? -3.F
                                                       : -1.25F};
        }
        constexpr unsigned   warmup = 12, measured = 36;
        constexpr std::array stages_to_time{Stage::Lighting,     Stage::ReceiverLights, Stage::Shadow,
                                            Stage::LocalShadows, Stage::Visibility,     Stage::LocalShadowMask};
        std::array<std::array<double, measured>, stages_to_time.size() + 1> times{};
        std::array<unsigned, stages_to_time.size()>                         executions{};
        double                                                              first_maps = 0;
        for (unsigned n = 0; n < warmup + measured; ++n) {
            if (moving)
                pose(fixture, n);
            if (!n || moving)
                view.set_interactive_world(world, frame);
            view.draw(world.camera, frame);
            auto const completed = view.latest_completed_frame();
            require(completed && completed->frame_id == view.last_recorded_frame_id(), "Missing light timing");
            auto const& plan = completed->plan;
            require(plan.available() && plan.effective.visibility_buffer() && plan.executes(Stage::ReceiverLights) == lists,
                    "Light benchmark provider fallback");
            require(plan.effective.technique == (shadows ? technique : Technique::Off), "Unexpected shadow method for light sweep");
            if (!shadows || technique == Technique::Off) {
                require(!plan.trace_local_shadows && !plan.pass(Stage::Shadow).required && !plan.pass(Stage::LocalShadows).required &&
                            !plan.pass(Stage::Visibility).required,
                        "Unshadowed lighting scheduled visibility work");
            }
            if (kind != Directional)
                require(!plan.pass(Stage::Shadow).required && !plan.pass(Stage::Visibility).required,
                        "Local lights scheduled directional shadows");
            auto const cost = frame_cost(*completed);
            for (unsigned j = 0; j < stages_to_time.size(); ++j) {
                auto stage = stages_to_time[j];
                if (!plan.executes(stage))
                    continue;
                double ms = cost.pass_ms[static_cast<unsigned>(stage)];
                if (!n && (stage == Stage::Shadow || stage == Stage::LocalShadows))
                    first_maps += ms;
                if (n >= warmup) {
                    ++executions[j];
                    times[j][n - warmup] = ms;
                }
            }
            if (n >= warmup)
                times.back()[n - warmup] = cost.total_ms;
        }
        auto const    image = view.capture_linear();
        std::uint64_t hash = 14695981039346656037ULL;
        auto const    width = direct_only ? 1920U : 1280U;
        auto const    height = direct_only ? 1080U : 720U;
        require(image.width == width && image.height == height && image.pixels.size() == 4U * width * height,
                "Unexpected light sweep resolution.");
        for (float channel : image.pixels) {
            require(std::isfinite(channel), "Nonfinite lighting channel.");
            hash = (hash ^ std::bit_cast<std::uint32_t>(channel)) * 1099511628211ULL;
        }
        double sum = 0, squared = 0;
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            double value = image.pixels[i];
            sum += value;
            squared += value * value;
        }
        require(std::isfinite(squared), "Invalid lighting output");
        for (auto& series : times)
            std::ranges::sort(series);
        auto const median = [](auto const& sorted) { return .5 * (sorted[(measured - 1) / 2] + sorted[measured / 2]); };
        json       row = {{"size", direct_only ? "1920x1080" : "1280x720"},
                          {"kind", kind == Point  ? "point"
                                   : kind == Spot ? "spot"
                                                  : "directional"},
                          {"count", count},
                          {"variant", variant},
                          {"technique", technique == Technique::Off                ? "off"
                                        : technique == Technique::Hard             ? "hard"
                                        : technique == Technique::Filtered         ? "filtered"
                                        : technique == Technique::ContactHardening ? "contact"
                                                                                   : "ray"},
                          {"first_maps", first_maps},
                          {"inline_rays", view.frame_plan().inline_local_shadows()},
                          {"executed_mask", view.frame_plan().executes(Stage::LocalShadowMask)},
                          {"rgba_hash", hash},
                          {"red", sum},
                          {"red_squared", squared},
                          {"gpu", median(times.back())},
                          {"p95", percentile(times.back(), .95)},
                          {"p99", percentile(times.back(), .99)},
                          {"worst", times.back().back()}};
        for (unsigned j = 0; j < stages_to_time.size(); ++j) {
            auto key = std::string(stages[static_cast<unsigned>(stages_to_time[j])].key);
            row[key] = median(times[j]);
            row[key + "_frames"] = executions[j];
        }
        std::cout << "LIGHT " << row.dump() << std::endl;
        return sum;
    };
    for (auto kind : {Directional, Point, Spot}) {
        double single = 0;
        for (auto count : {0U, 1U, 2U, 4U, 8U, 16U, 32U, 64U}) {
            double energy = run(kind, count, "dense");
            if (count)
                EXPECT_GT(energy, 0);
            if (kind != Directional) {
                if (count <= 1)
                    single = energy;
                EXPECT_NEAR(run(kind, count, "one-hit"), single, .001);
            }
        }
        if (direct_only)
            continue;
        if (kind != Directional) {
            for (auto layout : {"dense", "spread"}) {
                auto energy = run(kind, 32, layout);
                EXPECT_NEAR(run(kind, 32, std::string(layout) + "-lists"), energy, .00001 * energy);
            }
            for (auto variant : {"small", "broad", "layered", "miss", "range-near", "range-far"})
                run(kind, 32, variant);
        }
        for (auto camera : {"camera-near", "camera-far"})
            for (auto mode : {Technique::Off, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced})
                run(kind, 8, camera, mode, true);
        for (auto count : {1U, 2U, 4U, 8U, 16U, 32U, 64U}) {
            auto const off = run(kind, count, "static", Technique::Off, true);
            for (auto technique : {Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
                run(kind, count, "static", technique, true);
                if (count == 1) {
                    run(kind, count, "moving", technique, true);
                    EXPECT_NEAR(run(kind, count, "shadowless", technique), off, .00001 * off);
                }
            }
        }
    }
}
TEST(RendererBenchmarkHardware, LightScaling) { light_scaling(false); }
TEST(RendererBenchmarkHardware, DirectScaling1080) { light_scaling(true); }
TEST(RendererBenchmarkHardware, Offscreen) { run(false); }
TEST(RendererBenchmarkDesktop, Presentation) { run(true); }
} // namespace
} // namespace tajs::test::benchmark
