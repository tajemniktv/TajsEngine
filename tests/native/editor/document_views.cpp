#include "tests/support/environment.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/primary_cases.h"
#include "engine/graphics/diagnostics/adapter_identity.h"
#include "editor/asset_import.h"
#include "editor/content_browser.h"
#include "editor/editor_project.h"
#include "tests/support/graphics.h"
#include "tests/support/required_allocation_fault.h"
#include "engine/assets/engine_content.h"
#include "engine/project/project_authoring_session.h"
#include "engine/runtime/play_preview.h"
#include "engine/scene/authoring.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/platform/image.h"
#include "editor/asset_document_preview.h"
#include "editor/document_views.h"
#include "editor/scene_viewport.h"
#include "editor/viewport_camera.h"
#include "editor/diagnostics/diagnostics.h"
#include "editor/diagnostics/retained_history.h"
#include "editor/diagnostics/shader_stats.h"
#include "engine/core/document_json.h"
#include "engine/platform/diagnostics/artifact_identity.h"
#include "engine/scene/document.h"

#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using tajs::test::require;
void retained_history_coverage() {
    using namespace tajs;
    diagnostics::Snapshot snapshot;
    snapshot.settings.capture_event_limit = 2;
    snapshot.settings.capture_frame_limit = 1;
    snapshot.captured_at = 100;
    snapshot.event_cursor = snapshot.publication_cut.event_sequence = 3;
    snapshot.frame_cursor = snapshot.publication_cut.frame_sequence = 3;
    snapshot.statistics.events_overwritten = 7;
    snapshot.statistics.frames_overwritten = 4;
    snapshot.statistics.event_contention_drops = 2;
    snapshot.statistics.frame_contention_drops = 3;
    snapshot.statistics.event_queue_overflows = 3;
    snapshot.statistics.frame_queue_overflows = 2;
    for (std::uint64_t sequence = 1; sequence <= 3; ++sequence) {
        diagnostics::Event event;
        event.sequence = sequence;
        event.begin = sequence * 10;
        event.end = event.begin + 5;
        event.category = sequence == 2 ? diagnostics::Category::Editor : diagnostics::Category::Startup;
        snapshot.events.push_back(event);
        diagnostics::FrameSummary frame;
        frame.sequence = sequence;
        frame.begin = event.begin;
        frame.end = event.end;
        snapshot.frames.push_back(frame);
    }
    auto history = editor::retained_history(snapshot, {}, false);
    require(history.complete && history.truncated && history.dropped_events == 13 && history.dropped_frames == 11,
            "History loss must include overwritten records, staging losses and additional export-limit trimming.");
    require(history.events.size() == 2 && history.events.front().sequence == 2 && history.frames.size() == 1 &&
                history.frames.front().sequence == 3 && history.begin == 20 && history.end == 100,
            "Bounded exports must retain the newest records and derive their time window from those records.");
    diagnostics::CaptureManifest manifest;
    manifest.workload = {{"scene", "current"}, {"camera", "current"}, {"settings", "current"}, {"extent", "current"}};
    auto startup = editor::retained_history(snapshot, std::move(manifest), true);
    require(startup.events.size() == 2 && startup.events.front().sequence == 1 && startup.events.back().sequence == 3 &&
                startup.frames.empty() && startup.dropped_events == 12 && startup.dropped_frames == 9,
            "Startup export must select startup events before trimming, while disclosing lifetime loss counts.");
    require(startup.manifest.workload.at("scene") == "unknown" && !startup.manifest.workload.contains("camera") &&
                !startup.manifest.workload.contains("settings") && !startup.manifest.workload.contains("extent"),
            "Current project context cannot qualify the workload of retained startup events.");
    snapshot.statistics = {};
    snapshot.settings.capture_event_limit = snapshot.settings.capture_frame_limit = 3;
    auto clean = editor::retained_history(snapshot, {}, false);
    require(clean.complete && !clean.truncated && clean.dropped_events == 0 && clean.dropped_frames == 0,
            "A fully retained snapshot without producer losses must remain complete and untruncated.");
    snapshot.publication_cut.event_sequence = 4;
    snapshot.publication_cut.frame_sequence = 5;
    auto pending = editor::retained_history(snapshot, {}, false);
    require(!pending.complete && pending.truncated && pending.manifest.metadata.at("pending_event_reservations") == "1" &&
                pending.manifest.metadata.at("pending_frame_reservations") == "2",
            "Unpublished reservations must preserve explicit incomplete coverage through retained-history export.");
}
}

TEST(EditorViewportGpu, PlayPreviewSharesGeometryButOwnsItsAccumulation) {
    using namespace tajs;
    graphics::Device device(test::validation(graphics::ValidationMode::Api));
    auto             resources = std::make_shared<renderer::RenderResources>(device);
    auto const       shaders = test::shader_assets();
    auto             draft = std::make_shared<scene::SceneDocument>(scene::create_default_scene());
    auto             catalog = std::make_shared<assets::AssetDatabase>();
    scene::place_mesh(*draft, assets::engine_primitive_id(assets::PrimitiveKind::Box), "Box", {0, 0, 3});
    scene::RenderSettings settings;
    settings.lighting_transport = scene::LightingTransport::Path;
    settings.path_samples_per_frame = 1;
    settings.reference_seed = 42;
    settings.reference_sample_limit = 3;
    settings.reference_max_bounces = 2;
    editor::SceneViewport          viewport;
    editor::SceneDocumentViewState view;
    view.reference_override = true;
    viewport.refresh(*draft, *catalog, view, renderer::frame_options(settings), shaders, resources);
    SIZE const extent{64, 48};
    auto       work = viewport.plan(device, extent, false);
    ASSERT_TRUE(work.render);
    auto request = viewport.request(extent, work, viewport.display_camera(view), {}, {});
    request.prepare(extent, work, {});
    auto& edit = *request.target->renderer;
    ASSERT_EQ(request.frame.output, renderer::Output::PathReference);
    EXPECT_EQ(request.frame.path_seed, 42U);
    EXPECT_EQ(request.frame.reference_samples, 3U);
    EXPECT_EQ(request.frame.reference_bounces, 2U);
    edit.draw(request.camera, request.frame);
    edit.draw(request.camera, request.frame);
    ASSERT_EQ(edit.path_samples(), 2U);
    auto const before = edit.capture_linear(request.frame.output);
    {
        // Use the same draft, PlayPreview and device resource pool as the Play window.
        runtime::PlayPreview preview(assets::new_asset_id(), draft, catalog, renderer::render_extraction(settings));
        auto                 options = renderer::frame_options(preview.session().settings());
        options.presentation_supported = false;
        renderer::Renderer play(device, shaders, resources, renderer::RendererLifetime::WaitForIdle, options.ray_geometry_mode,
                                options.ray_build);
        play.resize(80, 48);
        auto const& world = preview.session().world();
        auto const  publication = play.set_interactive_world(world, options);
        EXPECT_EQ(publication.meshes_in_use, 1U);
        EXPECT_EQ(publication.mesh_uploads, 0U);
        EXPECT_NE(play.diagnostics_id(), edit.diagnostics_id());
        EXPECT_EQ(play.path_samples(), 0U);
        play.draw(world.camera, options);
        ASSERT_EQ(play.path_samples(), 1U);
        EXPECT_NE(play.preview_texture().resource, edit.preview_texture().resource);
        play.draw(world.camera, options);
        ASSERT_EQ(play.path_samples(), 2U);
        auto moved = world.camera;
        moved.position.x += .25F;
        play.camera_moved();
        play.draw(moved, options);
        EXPECT_EQ(play.path_samples(), 1U);
        EXPECT_EQ(edit.path_samples(), 2U);
        EXPECT_EQ(edit.capture_linear(request.frame.output).pixels, before.pixels);
    }
    // Closing PIE must leave the author's accumulation and resource bindings live.
    edit.draw(request.camera, request.frame);
    EXPECT_EQ(edit.path_samples(), 3U);
}

namespace {
// One preparation and one submission. Advancing either reader a second
// time here would conceal a stale binding or a late publication.
void draw_view_once(tajs::graphics::Device& device, SIZE extent, tajs::editor::SceneViewport& viewport,
                    tajs::editor::SceneDocumentViewState const& state) {
    auto work = viewport.plan(device, extent, false);
    ASSERT_TRUE(work.render);
    auto request = viewport.request(extent, work, viewport.display_camera(state), {}, {});
    request.prepare(extent, work, {});
    ASSERT_TRUE(work.render) << request.target->detail;
    auto const submit = [&] {
        static_cast<void>(device.begin());
        request.record(work);
        device.submit(true);
        request.target->submission = device.last_submission();
        request.target->renderer->collect_diagnostics();
    };
    if (viewport.playing()) {
        ASSERT_TRUE(request.play);
        ASSERT_EQ(request.play->view->submit(request.play->observation.version, submit), 0U);
    } else {
        submit();
    }
}
} // namespace

TEST(EditorViewportGpu, FailedEditPublicationWithdrawsPromotionBeforePlayResumes) {
    using namespace tajs;
    graphics::Device device(test::validation(graphics::ValidationMode::Api));
    auto const       resources = std::make_shared<renderer::RenderResources>(device);
    auto const       shaders = test::shader_assets();
    auto             draft = std::make_shared<scene::SceneDocument>();
    auto             catalog = std::make_shared<assets::AssetDatabase>();
    auto const       box = assets::engine_primitive_id(assets::PrimitiveKind::Box);
    auto const       entity = scene::place_mesh(*draft, box, "Box", {0, 0, 3});
    auto const&      mesh = *assets::engine_asset(box)->get<assets::StaticMeshAsset>();
    auto const       normal = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 128)})});
    auto const texture =
        catalog->create("Normal", assets::Texture2DAsset{.image = normal, .color_space = assets::TextureColorSpace::Linear});
    auto const material = catalog->create("Paint", assets::MaterialAsset{});
    catalog->set_material_texture(material, "normal_texture", assets::AssetTextureBinding{texture});
    scene::set_material_slot(*draft, entity, mesh.slots.at(mesh.primitives.front().slot).identifier(), material);

    scene::RenderSettings settings;
    settings.ao_enabled = settings.shadows_enabled = false;
    settings.mip_streaming_enabled = true;
    auto const                     options = renderer::frame_options(settings);
    editor::SceneViewport          edit, play;
    editor::SceneDocumentViewState detail, observer(detail.document);
    detail.framed = observer.framed = true;
    observer.camera.projection_kind = scene::CameraProjection::Orthographic;
    observer.camera.orthographic_width_m = observer.camera.orthographic_height_m = 8.F;
    detail.camera = observer.camera;
    detail.camera.orthographic_width_m = detail.camera.orthographic_height_m = .125F;
    edit.refresh(*draft, *catalog, detail, options, shaders, resources);
    play.refresh(*draft, *catalog, observer, options, shaders, resources);
    play.start_play(runtime::PlayPreview(assets::new_asset_id(), draft, catalog, renderer::render_extraction(settings),
                                         runtime::SessionMode::PlayWithoutPlayer),
                    observer.camera);
    constexpr SIZE extent{65, 65};
    play.poll_play(extent, 1.F);
    play.play()->drain();
    ASSERT_TRUE(play.poll_play(extent, 1.F));

    // Play skips the entire Edit update.
    auto const draw = [&](editor::SceneViewport& viewport, editor::SceneDocumentViewState const& state) {
        draw_view_once(device, extent, viewport, state);
    };
    ASSERT_NO_FATAL_FAILURE(draw(play, observer));
    auto&      running = *play.render_view()->renderer;
    auto const revision = running.world_revision();
    auto const first = running.last_recorded_frame_id();
    ASSERT_EQ(running.material_mips().streamed, 1U);
    ASSERT_EQ(running.material_mips().requested_mip, 3U);
    auto const cold = device.gpu_memory_snapshot().streaming.allocated_bytes;
    ASSERT_NO_FATAL_FAILURE(draw(edit, detail));
    auto& editing = *edit.render_view()->renderer;
    ASSERT_EQ(editing.material_mips().shared, 1U);
    ASSERT_EQ(editing.material_mips().requested_mip, 0U);
    ASSERT_EQ(editing.material_mips().resident_mip, 3U);
    ASSERT_EQ(editing.material_mips().pending, 1U);
    ASSERT_GT(device.gpu_memory_snapshot().streaming.allocated_bytes, cold);
    auto const image = editing.preview_texture().resource;
    ASSERT_NE(image, nullptr);

    // A bad draft fails during extraction, before a GPU request can report
    // a pipeline failure. The last image remains available for composition.
    auto invalid = *draft;
    invalid.set<scene::StaticMeshComponent>(entity, {.mesh = assets::new_asset_id()});
    ASSERT_THROW(edit.refresh(invalid, *catalog, detail, options, shaders, resources), std::invalid_argument);
    edit.publication_failed();
    ASSERT_TRUE(edit.failed());
    // No renderer access until the recording owner has returned control.
    EXPECT_GT(device.gpu_memory_snapshot().streaming.allocated_bytes, cold);
    EXPECT_FALSE(edit.plan(device, extent, true).render);
    device.wait_idle();
    EXPECT_EQ(device.gpu_memory_snapshot().streaming.allocated_bytes, cold);
    ASSERT_TRUE(edit.render_view() && edit.render_view()->renderer);
    EXPECT_EQ(edit.render_view()->renderer->preview_texture().resource, image);
    EXPECT_EQ(running.last_recorded_frame_id(), first);
    ASSERT_NO_FATAL_FAILURE(draw(play, observer));
    EXPECT_GT(running.last_recorded_frame_id(), first);
    EXPECT_EQ(running.world_revision(), revision);
    EXPECT_EQ(running.material_mips().merged_mip, 3U);
    EXPECT_EQ(running.material_mips().resident_mip, 3U);
    EXPECT_EQ(running.material_mips().pending, 0U);
    EXPECT_EQ(running.capture_surface_ids().pixels.at(65 * 65 / 2), entity);
    edit.refresh(*draft, *catalog, detail, options, shaders, resources);
    ASSERT_FALSE(edit.failed());
    ASSERT_NO_FATAL_FAILURE(draw(edit, detail));
    device.wait_idle();
    ASSERT_NO_FATAL_FAILURE(draw(edit, detail));
    auto& restored = *edit.render_view()->renderer;
    EXPECT_EQ(restored.material_mips().requested_mip, 0U);
    EXPECT_EQ(restored.material_mips().resident_mip, 0U);
    EXPECT_EQ(restored.capture_surface_ids().pixels.at(65 * 65 / 2), entity);
    EXPECT_EQ(running.world_revision(), revision);
    play.stop_play();
}

TEST(EditorViewportGpu, PlayKeepsItsPaintUntilEditCanFundTheLatestRevision) {
    using namespace tajs;
    graphics::Device device(test::validation(graphics::ValidationMode::Api));
    auto const       resources = std::make_shared<renderer::RenderResources>(device);
    auto const       shaders = test::shader_assets();
    auto             draft = std::make_shared<scene::SceneDocument>();
    auto             catalog = std::make_shared<assets::AssetDatabase>();
    auto const       box = assets::engine_primitive_id(assets::PrimitiveKind::Box);
    auto const       entity = scene::place_mesh(*draft, box, "Box", {0, 0, 3});
    auto const&      mesh = *assets::engine_asset(box)->get<assets::StaticMeshAsset>();
    // Even columns are bright. Mip 3 averages four bright and four black
    // columns to sRGB 188. Each version of the same asset has its own channel.
    auto const stripes = [](unsigned channel) {
        std::vector<std::uint8_t> pixels(512 * 512 * 4);
        for (unsigned i = 0; i < 512 * 512; ++i) {
            pixels[4 * i + channel] = i % 2 ? 0 : 255;
            pixels[4 * i + 3] = 255;
        }
        auto image =
            std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({512, 512, std::move(pixels)})});
        return assets::Texture2DAsset{.image = std::move(image), .color_space = assets::TextureColorSpace::SRgb};
    };
    auto const            texture = catalog->create("Stripes", stripes(0));
    assets::MaterialAsset paint;
    paint.surface.base_color = {1, 1, 1};
    paint.surface.unlit = true;
    auto const                  material = catalog->create("Paint", paint);
    assets::AssetTextureBinding binding{texture};
    binding.transform.offset = {.5F / 512, .5F / 512};
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    catalog->set_material_texture(material, "base_color_texture", binding);
    scene::set_material_slot(*draft, entity, mesh.slots.at(mesh.primitives.front().slot).identifier(), material);
    scene::RenderSettings settings;
    settings.ao_enabled = settings.shadows_enabled = false;
    settings.mip_streaming_enabled = true;
    auto const                     options = renderer::frame_options(settings);
    editor::SceneViewport          edit, play;
    editor::SceneDocumentViewState author, observer(author.document);
    author.framed = observer.framed = true;
    author.camera.projection_kind = scene::CameraProjection::Orthographic;
    author.camera.orthographic_width_m = author.camera.orthographic_height_m = 8.F;
    auto const far_camera = author.camera;
    observer.camera = author.camera;
    observer.camera.orthographic_width_m = observer.camera.orthographic_height_m = .125F;
    edit.refresh(*draft, *catalog, author, options, shaders, resources);
    play.refresh(*draft, *catalog, observer, options, shaders, resources);
    play.start_play(runtime::PlayPreview(assets::new_asset_id(), draft, catalog, renderer::render_extraction(settings),
                                         runtime::SessionMode::PlayWithoutPlayer),
                    observer.camera);
    constexpr SIZE extent{65, 65};
    play.poll_play(extent, 1.F);
    play.play()->drain();
    ASSERT_TRUE(play.poll_play(extent, 1.F));
    auto const check = [&](editor::SceneViewport& viewport, unsigned channel, unsigned mip) {
        auto& renderer = *viewport.render_view()->renderer;
        ASSERT_EQ(renderer.material_mips().streamed, 1U);
        EXPECT_EQ(renderer.material_mips().resident_mip, mip);
        constexpr unsigned center = 65 * 65 / 2;
        ASSERT_EQ(renderer.capture_surface_ids().pixels.at(center), entity);
        auto const image = renderer.capture_linear();
        for (unsigned i = 0; i < 3; ++i) {
            EXPECT_NEAR(image.pixels.at(4 * center + i), i == channel ? (mip ? .502886F : 1.F) : 0.F, .004F) << i;
        }
    };
    auto const memory = [&] { return device.gpu_memory_snapshot().streaming; };
    ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, edit, author));
    ASSERT_NO_FATAL_FAILURE(check(edit, 0, 3));
    auto const cold = memory();
    ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, play, observer));
    device.wait_idle();
    ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, play, observer));
    ASSERT_NO_FATAL_FAILURE(check(play, 0, 0));
    auto const full = memory().allocated_bytes;
    ASSERT_GT(full, cold.allocated_bytes);
    device.set_streaming_allocation_limit(full);
    edit.set_camera(author, observer.camera);
    ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, edit, author));
    ASSERT_NO_FATAL_FAILURE(check(edit, 0, 0));
    EXPECT_EQ(edit.render_view()->renderer->material_mips().shared, 1U);
    EXPECT_EQ(memory().allocated_bytes, full);

    // Both views have drawn A. Keep Play's immutable snapshot while Edit
    // replaces the same texture twice and neither replacement can promote.
    auto const live = play.render_view()->renderer->world_revision();
    auto       edited = *catalog;
    for (unsigned channel : {1U, 2U}) {
        SCOPED_TRACE(channel);
        auto const before = edit.render_view()->renderer->world_revision();
        edited.replace(texture, stripes(channel));
        edit.refresh(*draft, edited, author, options, shaders, resources);
        ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, edit, author));
        ASSERT_NO_FATAL_FAILURE(check(edit, channel, 3));
        auto& current = *edit.render_view()->renderer;
        EXPECT_NE(current.world_revision(), before);
        EXPECT_EQ(current.material_mips().requested_mip, 0U);
        EXPECT_EQ(current.material_mips().gpu_admission_blocked, 1U);
        EXPECT_EQ(current.material_mips().pending, 0U);
        ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, play, observer));
        ASSERT_NO_FATAL_FAILURE(check(play, 0, 0));
        EXPECT_EQ(play.render_view()->renderer->world_revision(), live);
        EXPECT_EQ(memory().allocated_bytes, full);
    }
    play.stop_play();
    device.wait_idle();
    EXPECT_EQ(memory().allocated_bytes, cold.allocated_bytes);
    ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, edit, author));
    ASSERT_NO_FATAL_FAILURE(check(edit, 2, 3));
    ASSERT_EQ(edit.render_view()->renderer->material_mips().pending, 1U);
    device.wait_idle();
    ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, edit, author));
    ASSERT_NO_FATAL_FAILURE(check(edit, 2, 0));
    EXPECT_EQ(memory().allocated_bytes, full);
    edit.set_camera(author, far_camera);
    ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, edit, author));
    ASSERT_NO_FATAL_FAILURE(check(edit, 2, 3));
    device.wait_idle();
    EXPECT_EQ(memory().allocated_bytes, cold.allocated_bytes);
    EXPECT_EQ(memory().pending_retirement_bytes, 0U);
    device.set_streaming_allocation_limit(cold.limit_bytes);
}

namespace {
using namespace tajs;

// Keep the replacement source on disk through reopen. Re-reading that file
// instead of the saved project bulk would bring back green after Undo.
void reviewed_swatch(editor::EditorProject& project, std::filesystem::path const& source, assets::AssetId& texture) {
    auto&                     session = project.session();
    bool const                replacement = static_cast<bool>(texture);
    std::vector<std::uint8_t> pixels(512 * 512 * 4);
    for (unsigned i = 0; i < pixels.size(); i += 4) {
        pixels[i + (replacement ? 1 : 0)] = pixels[i + 3] = 255;
    }
    auto const png = platform::encode_texture_png({512, 512, std::move(pixels)});
    ASSERT_TRUE(std::ofstream(source, std::ios::binary).write(reinterpret_cast<char const*>(png.data()), png.size()));

    editor::AssetImport reader;
    auto const          generation = project.generation();
    ASSERT_TRUE(reader.begin(session, generation, {.source = source, .existing = texture}));
    while (!reader.ready()) {
        std::this_thread::yield();
    }
    std::atomic_size_t progress{};
    auto               stage = session.stage_import();
    auto               review = editor::write_import(stage, generation, reader, {}, nullptr, false, progress);
    ASSERT_TRUE(review.needs_choice && review.draft && review.draft->proposal);
    auto draft = std::make_shared<editor::ImportDraft>(std::move(*review.draft));
    ASSERT_FALSE(draft->proposal->review.blocked()) << draft->proposal->review.summary;
    ASSERT_EQ(draft->refreshing, replacement);
    draft->approved = true;
    auto const accepted = editor::write_import(stage, generation, reader, {}, draft, false, progress);
    ASSERT_TRUE(accepted.selected);
    if (!replacement) {
        texture = accepted.selected;
    }
    ASSERT_EQ(accepted.selected, texture);
    session.accept_import(std::move(stage));
    // The editor queues the reviewed group's targeted save. The dirty
    // material is a reader of the image and must stay outside that group.
    ASSERT_EQ(accepted.save, (std::vector{scene::DocumentKey{scene::DocumentKind::Asset, texture}}));
    auto saved = project.begin_save(session.freeze_save(), accepted.save).get();
    session.accept_save(std::move(*saved.snapshot), saved.receipt);
    EXPECT_FALSE(session.dirty({scene::DocumentKind::Asset, texture}));
}

void check_reimport(graphics::Device& device, bool delayed) {
    SCOPED_TRACE(delayed ? "held" : "control");
    test::TestDirectory   temp;
    auto const            root = std::filesystem::absolute(temp.path());
    auto const            path = root / "Paint.tproject";
    auto const            source = root / "Paint.png";
    auto const            box = assets::engine_primitive_id(assets::PrimitiveKind::Box);
    auto const&           mesh = *assets::engine_asset(box)->get<assets::StaticMeshAsset>();
    auto const            slot = mesh.slots.at(mesh.primitives.front().slot).identifier();
    scene::SceneDocument  draft;
    auto const            entity = scene::place_mesh(draft, box, "Box", {0, 0, 3});
    assets::AssetDatabase initial;
    assets::MaterialAsset other;
    other.surface.roughness = .375F;
    auto const sentinel = initial.create("Sentinel", other);
    auto const level = initial.create("Main", assets::SceneAsset{draft});
    scene::create_native_project(path, "Paint", initial, level);
    assets::AssetId texture{}, material{};
    auto const      inspect = [&](scene::ProjectAuthoringSession const& session, std::string_view step, bool green) {
        SCOPED_TRACE(std::string(step));
        auto const* scene = session.find_scene(level);
        ASSERT_TRUE(scene && scene->document);
        auto const* geometry = scene::geometry_component(*scene->document, entity);
        ASSERT_TRUE(geometry && geometry->materials.size() == 1U);
        EXPECT_FALSE(session.dirty({scene::DocumentKind::Asset, sentinel}));
        EXPECT_EQ(geometry->materials.front().slot, slot);
        EXPECT_EQ(geometry->materials.front().material, material);
        auto const& db = *session.database();
        auto const* paint = db.find(material);
        auto const* image = db.find(texture);
        auto const* untouched = db.find(sentinel);
        ASSERT_TRUE(paint && image && untouched);
        auto const* surface = paint->get<assets::MaterialAsset>();
        auto const* tex = image->get<assets::Texture2DAsset>();
        auto const* marker = untouched->get<assets::MaterialAsset>();
        ASSERT_TRUE(surface && surface->surface.unlit && tex && tex->image && marker);
        EXPECT_EQ(surface->textures[0], assets::AssetTextureBinding{texture});
        EXPECT_EQ(surface->surface.base_color.x, .25F);
        EXPECT_EQ(surface->surface.base_color.y, .5F);
        EXPECT_EQ(surface->surface.base_color.z, 1.F);
        EXPECT_EQ(untouched->name, "Sentinel");
        EXPECT_EQ(marker->surface.roughness, .375F);
        auto const decoded = platform::decode_texture_image(tex->image->bytes());
        ASSERT_EQ(decoded.width, 512U);
        ASSERT_EQ(decoded.height, 512U);
        ASSERT_EQ(decoded.pixels.size(), 512U * 512 * 4);
        for (std::size_t i = 0; i < decoded.pixels.size(); i += 4) {
            if (decoded.pixels[i] != (green ? 0 : 255) || decoded.pixels[i + 1] != (green ? 255 : 0) || decoded.pixels[i + 2] ||
                decoded.pixels[i + 3] != 255) {
                FAIL() << "Wrong source pixel " << i / 4;
            }
        }
        std::cout << std::format("{} image={} revisions(image,paint,sentinel)={},{},{} dirty={} actions={}\n", step, green ? 'B' : 'A',
                                 image->revision, paint->revision, untouched->revision, session.dirty(), session.unsaved_actions());
    };
    {
        editor::EditorProject project;
        ASSERT_EQ(project.open(path).level, level);
        auto& session = project.session();
        ASSERT_NO_FATAL_FAILURE(reviewed_swatch(project, source, texture));
        assets::MaterialAsset paint;
        paint.surface.base_color = {1, 1, 1};
        paint.surface.unlit = true;
        paint.textures[0].texture = texture;
        auto catalog = std::make_shared<assets::AssetDatabase>(*session.database());
        material = catalog->create("Paint", paint);
        scene::set_material_slot(draft, entity, slot, material);
        auto settings = session.settings();
        settings.values.shadows_enabled = settings.values.ao_enabled = false;
        settings.values.mip_streaming_enabled = true;
        session.commit({.scene = level, .document = draft, .database = std::move(catalog), .settings = settings});
        session.save_all();
        ASSERT_FALSE(session.dirty());
        std::cout << std::format("{} saved scene={} entity={} paint={} texture={} sentinel={}\n", delayed ? "held" : "control",
                                 assets::asset_id_string(level), entity, assets::asset_id_string(material),
                                 assets::asset_id_string(texture), assets::asset_id_string(sentinel));
        paint.surface.base_color = {.25F, .5F, 1.F};
        catalog = std::make_shared<assets::AssetDatabase>(*session.database());
        catalog->replace(material, paint);
        session.commit({.database = std::move(catalog), .label = "Tint"});
        constexpr auto undo = scene::HistoryDirection::Undo;
        auto const     tint = session.preview_restore(undo).action;
        ASSERT_TRUE(session.dirty({scene::DocumentKind::Asset, material}));
        ASSERT_NO_FATAL_FAILURE(inspect(session, "launch", false));

        auto const                     resources = std::make_shared<renderer::RenderResources>(device);
        auto const                     shaders = test::shader_assets();
        auto const                     options = renderer::frame_options(settings.values);
        editor::SceneViewport          edit, play;
        editor::SceneDocumentViewState author, observer(author.document);
        author.framed = observer.framed = true;
        author.camera.projection_kind = scene::CameraProjection::Orthographic;
        author.camera.orthographic_width_m = author.camera.orthographic_height_m = .125F;
        observer.camera = author.camera;
        auto const refresh = [&] {
            edit.refresh(*session.find_scene(level)->document, *session.database(), author, options, shaders, resources);
        };
        refresh();
        auto const* launch = session.find_scene(level);
        play.refresh(*launch->document, *session.database(), observer, options, shaders, resources);
        play.start_play(runtime::PlayPreview(level, launch->document, session.database(), renderer::render_extraction(settings.values),
                                             runtime::SessionMode::PlayWithoutPlayer),
                        observer.camera);
        constexpr SIZE extent{65, 65};
        play.poll_play(extent, 1.F);
        play.play()->drain();
        ASSERT_TRUE(play.poll_play(extent, 1.F));
        auto const memory = [&] { return device.gpu_memory_snapshot().streaming; };
        auto const sample = [&](editor::SceneViewport& view, std::string_view step, bool green) {
            SCOPED_TRACE(std::string(step));
            ASSERT_NO_FATAL_FAILURE(draw_view_once(device, extent, view, &view == &play ? observer : author));
            auto&       gpu = *view.render_view()->renderer;
            auto const& mips = gpu.material_mips();
            ASSERT_TRUE(test::visibility_buffer.matches(gpu.frame_plan()));
            ASSERT_EQ(gpu.frame_plan().primary.fallback, renderer::FrameFallback::None);
            ASSERT_EQ(mips.streamed, 1U);
            constexpr unsigned center = 65 * 65 / 2;
            ASSERT_EQ(gpu.capture_surface_ids().pixels.at(center), entity);
            auto const image = gpu.capture_linear();
            ASSERT_GE(image.pixels.size(), 4U * center + 3);
            auto const* rgb = image.pixels.data() + 4 * center;
            auto const  rev = gpu.world_revision();
            std::cout << std::format("{} frame={} world={}/{}/{} rgb={},{},{} mip={} pending={} upload={} streaming={} retiring={}\n", step,
                                     view.render_view()->submission, rev.world, rev.generation, rev.revision, rgb[0], rgb[1], rgb[2],
                                     mips.resident_mip, mips.pending, mips.uploaded_bytes, memory().allocated_bytes,
                                     memory().pending_retirement_bytes);
            // Solid endpoint texels times the unsaved linear tint. Allow one
            // 8-bit step for intermediate surface storage and readback.
            EXPECT_NEAR(rgb[0], green ? 0.F : .25F, .004F);
            EXPECT_NEAR(rgb[1], green ? .5F : 0.F, .004F);
            EXPECT_NEAR(rgb[2], 0.F, .004F);
        };
        ASSERT_NO_FATAL_FAILURE(sample(play, "Play launch", false));
        ASSERT_NO_FATAL_FAILURE(sample(play, "Play detailed", false));
        auto const& running = *play.render_view()->renderer;
        auto const  live = running.world_revision();
        ASSERT_EQ(running.material_mips().resident_mip, 0U);
        ASSERT_NO_FATAL_FAILURE(sample(edit, "Edit launch", false));
        auto const baseline = memory().allocated_bytes;
        ASSERT_NO_FATAL_FAILURE(reviewed_swatch(project, source, texture));
        auto const import = session.preview_restore(undo);
        ASSERT_NE(import.action, tint);
        ASSERT_TRUE(session.dirty({scene::DocumentKind::Asset, material}));
        std::cout << std::format("history tint={} import={} {}\n", tint, import.action, import.label);
        ASSERT_NO_FATAL_FAILURE(inspect(session, "accepted", true));
        auto distant = observer.camera;
        distant.orthographic_width_m = distant.orthographic_height_m = 8.F;
        edit.set_camera(author, distant);
        refresh();
        ASSERT_NO_FATAL_FAILURE(sample(edit, "Edit coarse B", true));
        auto& gpu = *edit.render_view()->renderer;
        ASSERT_EQ(gpu.material_mips().resident_mip, 3U);
        ASSERT_NO_FATAL_FAILURE(sample(play, "Play during B", false));
        edit.set_camera(author, observer.camera);
        auto const coarse = gpu.material_mips().uploaded_bytes;
        auto const copies = device.upload_staging_stats();
        auto const promotion = [&] {
            auto const& mips = gpu.material_mips();
            auto const  transfers = device.upload_staging_stats();
            require(mips.pending == 1 && mips.uploaded_bytes > coarse && mips.requested_mip == 0 && memory().allocated_bytes > baseline,
                    "B must own a submitted detail range while Play retains A.");
            std::cout << std::format("detail bytes={} pending={} copied_tail={} reused_tail={} copies={} fallback={} streaming={}\n",
                                     mips.uploaded_bytes - coarse, mips.pending_bytes, mips.copied_bytes, mips.reused_bytes,
                                     transfers.copy_submissions - copies.copy_submissions, transfers.copy_fallbacks - copies.copy_fallbacks,
                                     memory().allocated_bytes);
        };
        auto const restore = [&] {
            auto const change = session.restore(undo);
            ASSERT_EQ(change.documents, (std::vector{scene::DocumentKey{scene::DocumentKind::Asset, texture}}));
            ASSERT_EQ(session.preview_restore(undo).action, tint);
            ASSERT_EQ(session.preview_restore(scene::HistoryDirection::Redo).action, import.action);
            ASSERT_TRUE(session.dirty({scene::DocumentKind::Asset, material}));
            ASSERT_TRUE(session.dirty({scene::DocumentKind::Asset, texture}));
            refresh();
            ASSERT_NO_FATAL_FAILURE(inspect(session, "Undo", false));
        };
        if (delayed) {
            device.wait_idle();
            std::uint64_t upload = 0;
            // Gate the direct queue fence that makes B usable, even when
            // the copy engine has already finished transferring the prefix.
            test::run_with_gpu_held(device, [&] {
                auto work = edit.plan(device, extent, false);
                require(work.render, "Edit must request detail.");
                auto       request = edit.request(extent, work, edit.display_camera(author), {}, {});
                auto const before = device.last_submission();
                request.prepare(extent, work, {});
                upload = device.last_submission();
                promotion();
                require(work.render && upload == before + 1 && !device.submission_complete(upload),
                        "B needs a submitted and incomplete promotion.");
                static_cast<void>(device.begin());
                request.record(work);
                device.submit(false);
                request.target->submission = device.last_submission();
                std::cout << std::format("held upload={} frame={}\n", upload, request.target->submission);
                restore();
                auto const next = edit.plan(device, extent, false);
                require(!device.submission_complete(upload) && !next.render && next.waiting_for_submission,
                        "Undo must finish while B is held and defer viewport replacement.");
                std::cout << "Undo complete, promotion pending, viewport waiting, releasing gate\n";
            });
            ASSERT_FALSE(testing::Test::HasFatalFailure());
            device.wait_idle();
            ASSERT_TRUE(device.submission_complete(upload));
            ASSERT_TRUE(device.submission_complete(edit.render_view()->submission));
            edit.render_view()->renderer->collect_diagnostics();
            std::cout << std::format("late completion={} streaming={}\n", upload, memory().allocated_bytes);
        } else {
            ASSERT_NO_FATAL_FAILURE(sample(edit, "Edit promoting B", true));
            promotion();
            ASSERT_NO_FATAL_FAILURE(sample(edit, "Edit detailed B", true));
            ASSERT_EQ(gpu.material_mips().resident_mip, 0U);
            ASSERT_NO_FATAL_FAILURE(sample(play, "Play alongside detailed B", false));
            ASSERT_NO_FATAL_FAILURE(restore());
        }
        ASSERT_NO_FATAL_FAILURE(sample(edit, "Edit first restored", false));
        ASSERT_NO_FATAL_FAILURE(sample(play, "Play after Undo", false));
        ASSERT_NO_FATAL_FAILURE(sample(edit, "Edit settled", false));
        auto const& settled = edit.render_view()->renderer->material_mips();
        EXPECT_EQ(settled.resident_mip, 0U);
        EXPECT_EQ(settled.pending, 0U);
        EXPECT_EQ(running.world_revision(), live);
        EXPECT_EQ(memory().allocated_bytes, baseline);
        EXPECT_EQ(memory().pending_retirement_bytes, 0U);
        play.stop_play();
        ASSERT_NO_FATAL_FAILURE(sample(edit, "Edit after Stop", false));
        play.refresh(*session.find_scene(level)->document, *session.database(), observer, options, shaders, resources);
        ASSERT_NO_FATAL_FAILURE(sample(play, "Rejoined Edit", false));
        ASSERT_NO_FATAL_FAILURE(inspect(session, "before Save", false));
        ASSERT_EQ(session.preview_restore(undo).action, tint);
        ASSERT_TRUE(session.dirty({scene::DocumentKind::Asset, material}));
        auto saved = project.begin_save(session.freeze_save(), std::nullopt).get();
        session.accept_save(std::move(*saved.snapshot), saved.receipt);
        ASSERT_FALSE(session.dirty());
    }
    editor::EditorProject reopened;
    ASSERT_EQ(reopened.open(path).level, level);
    EXPECT_FALSE(reopened.session().dirty());
    EXPECT_FALSE(reopened.session().can_undo());
    ASSERT_NO_FATAL_FAILURE(inspect(reopened.session(), "reopened", false));
}
} // namespace

TEST(EditorViewportGpu, ReviewedReimportUndoPreservesPlayAndSavedPaint) {
    using namespace tajs;
    graphics::Device device(test::validation(graphics::ValidationMode::Api));
    auto const       info = graphics::adapter_identity(device.native().GetAdapterLuid());
    std::cout << std::format("device={} driver={}\n", info.at("device"), info.at("driver"));
    ASSERT_NO_FATAL_FAILURE(check_reimport(device, false));
    ASSERT_NO_FATAL_FAILURE(check_reimport(device, true));
}

TEST(EditorViewportGpu, SteadyFramesOverlapButResizeAndPublicationWait) {
    using namespace tajs;
    graphics::Device               device(test::validation(graphics::ValidationMode::Api));
    auto const                     document = scene::create_default_scene();
    assets::AssetDatabase const    assets;
    editor::SceneViewport          viewport;
    editor::SceneDocumentViewState view;
    auto const                     options = renderer::frame_options(scene::RenderSettings{});
    viewport.refresh(document, assets, view, options, test::shader_assets(), std::make_shared<renderer::RenderResources>(device));
    SIZE const extent{96, 64};
    auto       work = viewport.plan(device, extent, false);
    ASSERT_TRUE(work.render);
    auto request = viewport.request(extent, work, viewport.display_camera(view), {}, {});
    request.prepare(extent, work, {});
    auto& gpu = *request.target->renderer;
    gpu.draw(request.camera, request.frame);
    auto const warm = gpu.last_recorded_frame_id();
    // Hold the queue after warmup. A stable view must be able to record
    // different camera frames into all slots before any one retires.
    struct Gate {
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        ~Gate() {
            if (fence)
                fence->Signal(1);
        }
    } gate;
    ASSERT_TRUE(SUCCEEDED(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate.fence))));
    device.enqueue_wait(*gate.fence.Get(), 1);
    for (unsigned index = 0; index < graphics::CommandQueue::slot_count; ++index) {
        auto pending = viewport.plan(device, extent, true);
        ASSERT_TRUE(pending.render);
        ASSERT_FALSE(pending.waiting_for_submission);
        auto camera = viewport.display_camera(view);
        camera.position.x += static_cast<float>(index) * .1F;
        auto next = viewport.request(extent, pending, camera, {}, {});
        next.prepare(extent, pending, {});
        ASSERT_TRUE(pending.render);
        ASSERT_NE(device.try_begin_frame(), nullptr);
        next.record(pending);
        device.submit(false);
        next.target->submission = device.last_submission();
        EXPECT_FALSE(device.submission_complete(next.target->submission));
    }
    EXPECT_NE(device.frame_slot_event(), nullptr);
    EXPECT_TRUE(gpu.diagnostics_history(warm).empty());
    auto const resize = viewport.plan(device, {128, 72}, false);
    EXPECT_FALSE(resize.render);
    EXPECT_TRUE(resize.waiting_for_submission);
    viewport.stage(document, assets, view, options);
    auto const publish = viewport.plan(device, extent, false);
    EXPECT_FALSE(publish.render);
    EXPECT_TRUE(publish.waiting_for_submission);
    ASSERT_TRUE(SUCCEEDED(gate.fence->Signal(1)));
    device.wait_idle();
    gpu.collect_diagnostics();
    EXPECT_EQ(gpu.diagnostics_history(warm).size(), graphics::CommandQueue::slot_count);
    EXPECT_TRUE(viewport.plan(device, extent, false).render);
}

TEST(EditorViewportGpu, MaterialAllocationRetryPublishesTheLatestScene) {
    using namespace tajs;
    graphics::Device      device(test::validation(graphics::ValidationMode::Api));
    auto const            resources = std::make_shared<renderer::RenderResources>(device);
    auto const            shaders = test::shader_assets();
    auto                  document = scene::create_default_scene();
    assets::AssetDatabase assets;
    auto const            box = assets::engine_primitive_id(assets::PrimitiveKind::Box);
    auto const            entity = scene::place_mesh(document, box, "Painted box", {0, 0, 3});
    auto const&           mesh = *assets::engine_asset(box)->get<assets::StaticMeshAsset>();
    auto const            slot = mesh.slots.at(mesh.primitives.front().slot).identifier();
    assets::MaterialAsset paint;
    paint.surface.base_color = {1.F, 1.F, 1.F};
    auto const material = assets.create("Paint", paint);
    scene::set_material_slot(document, entity, slot, material);

    editor::SceneViewport          viewport;
    editor::SceneDocumentViewState view;
    view.framed = true;
    view.output = renderer::Output::BaseColor;
    renderer::FrameOptions options{.ambient_occlusion = false};
    SIZE const             extent{65, 65};
    auto const             refresh = [&] { viewport.refresh(document, assets, view, options, shaders, resources); };
    auto const             edit = [&](std::string name, std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
        auto image =
            std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({1, 1, {red, green, blue, 255}})});
        auto const texture = assets.create(
            std::move(name), assets::Texture2DAsset{.image = std::move(image), .color_space = assets::TextureColorSpace::Linear});
        assets.set_material_texture(material, "base_color_texture", assets::AssetTextureBinding{texture});
        refresh();
    };
    auto const prepare = [&] {
        auto work = viewport.plan(device, extent, false);
        EXPECT_TRUE(work.render);
        auto request = viewport.request(extent, work, viewport.display_camera(view), {}, {});
        request.prepare(extent, work, {});
        return request;
    };
    auto const draw = [&](editor::SceneViewport::Request const& request) {
        auto& renderer = *request.target->renderer;
        renderer.draw(request.camera, request.frame);
        auto const image = renderer.capture_linear(renderer::Output::BaseColor);
        auto const center = 4U * (image.height / 2U * image.width + image.width / 2U);
        return std::array{image.pixels.at(center), image.pixels.at(center + 1U), image.pixels.at(center + 2U)};
    };
    auto const expect_color = [](std::array<float, 3> color, std::array<float, 3> expected) {
        for (std::size_t channel = 0; channel < color.size(); ++channel) {
            EXPECT_NEAR(color[channel], expected[channel], .02F);
        }
    };
    auto const fail_allocation = [&] {
        graphics::test_hooks::fail_required_allocation(device.native(), graphics::MemorySubsystem::Materials, 0);
        EXPECT_THROW(prepare(), renderer::MaterialTextureAllocationError);
        EXPECT_FALSE(graphics::test_hooks::clear_required_allocation_fault());
        // The editor host reports a failed prepare and keeps the previous view.
        viewport.render_view()->pipelines = renderer::PipelinePreparation::State::Failed;
    };

    refresh();
    auto const baseline = prepare();
    auto&      gpu = *baseline.target->renderer;
    expect_color(draw(baseline), {1.F, 1.F, 1.F});
    auto const baseline_revision = gpu.world_revision();

    edit("Red paint", 255, 0, 0);
    fail_allocation();
    EXPECT_EQ(gpu.world_revision(), baseline_revision);
    expect_color(draw(baseline), {1.F, 1.F, 1.F});
    EXPECT_FALSE(viewport.plan(device, extent, true).render);
    EXPECT_FALSE(viewport.plan(device, extent, false).render);
    viewport.retry_pipelines();
    expect_color(draw(prepare()), {1.F, 0.F, 0.F});
    auto const red_revision = gpu.world_revision();
    EXPECT_NE(red_revision, baseline_revision);

    edit("Green paint", 0, 255, 0);
    fail_allocation();
    EXPECT_EQ(gpu.world_revision(), red_revision);
    edit("Blue paint", 0, 0, 255);
    expect_color(draw(prepare()), {0.F, 0.F, 1.F});
}

TEST(EditorViewportGpu, MaterialPreviewKeepsOldFrameDisclosedUntilReplacementRecords) {
    using namespace tajs;
    using namespace std::chrono_literals;
    using editor::AssetPreviewState;

    graphics::Device             device(test::validation(graphics::ValidationMode::Api));
    auto                         resources = std::make_shared<renderer::RenderResources>(device);
    editor::AssetDocumentPreview preview(test::shader_assets(), resources, 1);
    auto const                   original = std::make_shared<assets::AssetDatabase>();
    assets::MaterialAsset        paint;
    paint.surface.roughness = .2F;
    auto const                     material = original->create("Preview paint", paint);
    scene::ProjectAuthoringSession session;
    session.reset({}, original);
    scene::DocumentKey const document{scene::DocumentKind::Asset, material};
    auto const               edit = [&](std::string_view value) {
        auto catalog = std::make_shared<assets::AssetDatabase>(*session.database());
        ASSERT_TRUE(catalog->set_material_parameter(material, "roughness", value));
        session.commit({.database = std::move(catalog)});
    };

    std::promise<void> release_old_edit;
    edit("0.4");
    auto old_edit = *session.database()->find(material);
    paint = *old_edit.get<assets::MaterialAsset>();
    old_edit.payload.reset();
    old_edit.deferred_payload = std::make_shared<assets::DeferredAssetPayload>(
        assets::AssetKind::Material, std::vector<assets::AssetId>{}, [gate = release_old_edit.get_future().share(), paint] {
            gate.get();
            return std::make_shared<assets::AssetPayload const>(paint);
        });
    auto const delayed = std::make_shared<assets::AssetDatabase>(assets::AssetDatabase::from_records(std::span(&old_edit, 1U)));

    auto const prepare = [&](std::shared_ptr<assets::AssetDatabase const> const& database) { preview.prepare(material, database, 64, 64); };
    auto const draw = [&](bool submit = true) {
        auto* const list = device.try_begin_frame();
        if (!list)
            return false;
        std::vector<ui::ImageBinding> images;
        auto const                    previous_frame = preview.scene_image_id();
        preview.snapshot()(images);
        auto const recorded = preview.scene_image_id() != previous_frame;
        if (submit) {
            device.submit();
            preview.recording_submitted();
        } else {
            device.cancel_recording();
        }
        preview.accept_recording();
        return !images.empty() && (submit || recorded);
    };
    auto const poll = [](auto ready) {
        auto const deadline = std::chrono::steady_clock::now() + 10s;
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(1ms);
        }
        return true;
    };
    ASSERT_TRUE(poll([&] {
        prepare(original);
        return draw() && preview.state().status.state == AssetPreviewState::Ready;
    }));
    auto const original_frame = preview.scene_image_id();
    auto const original_revision = preview.state().displayed_revision;
    ASSERT_NE(original_frame, 0U);
    ASSERT_NE(original_revision, 0U);

    prepare(delayed);
    edit("0.8");
    auto const latest = session.database();
    prepare(latest);
    EXPECT_EQ(preview.state().status.state, AssetPreviewState::Stale);
    EXPECT_EQ(preview.state().displayed_revision, original_revision);
    EXPECT_EQ(preview.scene_image_id(), original_frame);
    release_old_edit.set_value();
    ASSERT_TRUE(poll([&] {
        prepare(latest);
        return preview.world().sections.front().material.roughness != .2F;
    }));
    EXPECT_FLOAT_EQ(preview.world().sections.front().material.roughness, .8F);
    EXPECT_EQ(preview.scene_image_id(), original_frame);
    EXPECT_EQ(preview.state().status.state, AssetPreviewState::Stale);
    ASSERT_TRUE(poll([&] {
        prepare(latest);
        return draw(false);
    }));
    EXPECT_EQ(preview.state().status.state, AssetPreviewState::Stale);
    EXPECT_EQ(preview.state().displayed_revision, original_revision);
    EXPECT_EQ(preview.scene_image_id(), original_frame);
    ASSERT_TRUE(poll([&] {
        prepare(latest);
        return draw() && preview.state().status.state == AssetPreviewState::Ready;
    }));
    auto const first_latest_frame = preview.scene_image_id();
    EXPECT_NE(first_latest_frame, original_frame);

    // Supersede an edit that has prepared a render World but has not recorded
    // an image. While the next request builds, the earlier image is still shown.
    ASSERT_TRUE(poll([&] {
        prepare(delayed);
        return preview.world().sections.front().material.roughness != .8F;
    }));
    EXPECT_FLOAT_EQ(preview.world().sections.front().material.roughness, .4F);
    prepare(latest);
    EXPECT_TRUE(draw());
    EXPECT_EQ(preview.scene_image_id(), first_latest_frame);
    EXPECT_EQ(preview.state().status.state, AssetPreviewState::Stale);
    ASSERT_TRUE(poll([&] {
        prepare(latest);
        return draw() && preview.state().status.state == AssetPreviewState::Ready;
    }));
    auto const latest_frame = preview.scene_image_id();
    auto const latest_revision = preview.state().displayed_revision;
    EXPECT_GT(latest_revision, original_revision);

    // A native catalog can expose valid indexed metadata for a payload that
    // fails to load. Reuse the previous frame while reporting that failure.
    auto damaged = *latest->find(material);
    damaged.payload.reset();
    damaged.deferred_payload = std::make_shared<assets::DeferredAssetPayload>(
        assets::AssetKind::Material, std::vector<assets::AssetId>{},
        []() -> std::shared_ptr<assets::AssetPayload const> { throw std::runtime_error("Material payload could not be read."); });
    auto const broken = std::make_shared<assets::AssetDatabase>(assets::AssetDatabase::from_records(std::span(&damaged, 1U)));
    ASSERT_TRUE(poll([&] {
        prepare(broken);
        return !preview.wants_frame();
    }));
    EXPECT_EQ(preview.state().status.diagnostic, "Material payload could not be read.");
    EXPECT_EQ(preview.state().status.state, AssetPreviewState::Stale);
    EXPECT_EQ(preview.state().displayed_revision, latest_revision);
    preview.input({.type = ui::InputType::PointerMove, .position = {2.F, 1.F}});
    EXPECT_TRUE(draw());
    EXPECT_EQ(preview.scene_image_id(), latest_frame);
    EXPECT_FALSE(preview.wants_frame()) << "A failed replacement cannot service an orbit. Do not schedule redraws indefinitely.";
    ASSERT_TRUE(poll([&] {
        prepare(latest);
        return draw() && preview.state().status.state == AssetPreviewState::Ready;
    }));
    EXPECT_GT(preview.scene_image_id(), latest_frame);
    EXPECT_TRUE(preview.state().status.diagnostic.empty());

    // A view-only mesh change needs a new camera fit, but the prior frame
    // stays visible until the replacement is submitted.
    auto const sphere_frame = preview.scene_image_id();
    auto const plane = assets::engine_primitive_id(assets::PrimitiveKind::Plane);
    auto const prepare_plane = [&] { preview.prepare(material, latest, 64, 64, false, false, {.mesh = plane, .backlight = true}); };
    ASSERT_TRUE(poll([&] {
        prepare_plane();
        return preview.world().lights.at(0).properties.direction.y < 0.F;
    }));
    EXPECT_EQ(preview.world().sections.at(0).mesh, assets::primitive_mesh(assets::PrimitiveKind::Plane));
    EXPECT_EQ(preview.state().status.state, AssetPreviewState::Stale);
    EXPECT_EQ(preview.scene_image_id(), sphere_frame);
    EXPECT_FLOAT_EQ(preview.camera().position.y, preview.world().camera.position.y);
    ASSERT_TRUE(poll([&] {
        prepare_plane();
        return draw() && preview.state().status.state == AssetPreviewState::Ready;
    }));
    EXPECT_GT(preview.scene_image_id(), sphere_frame);
    preview.release_inactive_resources();
    ASSERT_TRUE(session.dirty(document));
    auto const roughness = [&] { return session.database()->find(material)->get<assets::MaterialAsset>()->surface.roughness; };
    EXPECT_FLOAT_EQ(roughness(), .8F);
    session.restore(scene::HistoryDirection::Undo, document);
    EXPECT_FLOAT_EQ(roughness(), .4F);
    session.restore(scene::HistoryDirection::Redo, document);
    EXPECT_FLOAT_EQ(roughness(), .8F);
}

TEST(EditorDocumentViews, FreeCameraSurvivesReopeningWithoutChangingProjection) {
    using namespace tajs;
    test::TestDirectory               temp;
    auto const                        project = assets::new_asset_id();
    auto const                        level = assets::new_asset_id();
    editor::ViewportCameraStore const store{temp.path(), project};
    scene::Camera                     camera{.position = {-4, 8, 2}, .yaw = .3F, .pitch = -.25F};
    EXPECT_FALSE(store.restore(level, camera));
    store.save(level, camera);
    camera.position.x = 5;
    store.save(level, camera);
    scene::Camera                     restored{.far_distance_m = 1720.F};
    editor::ViewportCameraStore const reopened{temp.path(), project};
    EXPECT_FALSE(reopened.restore(assets::new_asset_id(), restored));
    editor::ViewportCameraStore const other{temp.path(), assets::new_asset_id()};
    EXPECT_FALSE(other.restore(level, restored));
    ASSERT_TRUE(reopened.restore(level, restored));
    EXPECT_EQ(restored.position.x, 5);
    EXPECT_EQ(restored.position.y, 8);
    EXPECT_EQ(restored.position.z, 2);
    EXPECT_EQ(restored.yaw, .3F);
    EXPECT_EQ(restored.pitch, -.25F);
    EXPECT_EQ(restored.far_distance_m, 1720.F);
    std::ofstream(std::filesystem::path(temp.path()) / "viewport-cameras" / assets::asset_id_string(project) /
                  (assets::asset_id_string(level) + ".json"))
        << "[1,2,3,4,5]";
    EXPECT_FALSE(reopened.restore(level, restored));
    EXPECT_EQ(restored.position.x, 5);
}

TEST(EditorDocumentViews, StaticTranslationGesture) {
    using namespace tajs;
    auto                        document = scene::create_default_scene();
    assets::AssetDatabase const database;
    auto const                  box = assets::engine_primitive_id(assets::PrimitiveKind::Box);
    auto const mover = scene::place_mesh(document, assets::engine_primitive_id(assets::PrimitiveKind::Column), "Mover", {0, 0, 3});
    auto const parent = scene::place_mesh(document, box, "Anchor", {-4, 0, 3});
    scene::place_mesh(document, box, "Right", {4, 0, 3});
    auto const                     child = scene::place_mesh(document, box, "Child", {0, 1, 0}, parent);
    editor::SceneViewport          viewport;
    editor::SceneDocumentViewState view;
    renderer::FrameOptions         frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    frame.transmission = false;
    auto refresh = [&] { viewport.refresh(document, database, view, frame, {}, {}); };
    refresh();
    EXPECT_FALSE(viewport.translate_gesture(document, database, parent));
    EXPECT_FALSE(viewport.translate_gesture(document, database, child));
    ASSERT_TRUE(viewport.translate_gesture(document, database, mover));
    auto const layout = viewport.world().animation_layout;
    ASSERT_TRUE(layout);
    ASSERT_EQ(layout->dynamic_sections.size(), 1U);
    auto const index = layout->dynamic_sections.front();
    auto const original = document.record(mover);
    auto       moved = original;
    moved.position.x = 1;
    document.replace(moved);
    ASSERT_TRUE(viewport.translate_gesture(document, database, mover));
    EXPECT_EQ(viewport.world().animation_layout, layout);
    auto const  full = scene::extract_render_world(document, database);
    auto const& row = viewport.world().sections.at(index);
    EXPECT_EQ(row.id, mover);
    EXPECT_EQ(row.transform._41, full.sections.at(index).transform._41);
    EXPECT_EQ(row.bounds.max.x, full.sections.at(index).bounds.max.x);
    auto request = viewport.request({64, 64}, {.render = true, .pipelines = {}}, viewport.display_camera(view), {}, {});
    ASSERT_TRUE(request.world);
    EXPECT_EQ(request.world->queued_rows(), 1U);
    moved.position.x = 20;
    document.replace(moved);
    EXPECT_FALSE(viewport.translate_gesture(document, database, mover));
    EXPECT_EQ(row.transform._41, 1.F);
    document.replace(original);
    viewport.invalidate_publication();
    EXPECT_FALSE(viewport.translate_gesture(document, database, mover));
    refresh();
    EXPECT_FALSE(viewport.world().animation_layout);
    EXPECT_EQ(viewport.world().sections.at(index).transform._41, 0.F);
    auto const other = scene::place_mesh(document, box, "Other", {0, 0, 3});
    refresh();
    ASSERT_TRUE(viewport.translate_gesture(document, database, other));
    frame.technique = renderer::Technique::RayTraced;
    refresh();
    EXPECT_FALSE(viewport.translate_gesture(document, database, mover));
}

TEST(EditorDocumentViews, RedoRecoversOnlyAnUnchangedSelection) {
    using namespace tajs;
    scene::SceneDocument           before;
    auto const                     first = before.insert({.name = "Box"});
    auto                           after = before;
    auto const                     second = after.insert({.name = "Sphere"});
    editor::SceneDocumentViewState main, detached(main.document);
    main.document->select(first);
    detached.document->select(second, ui::SelectionChange::Add);
    main.document->reconcile(before);
    EXPECT_EQ(detached.document->primary(), first);
    EXPECT_FALSE(detached.document->selection().contains(second));
    detached.document->reconcile(after);
    EXPECT_EQ(main.document->primary(), second);
    EXPECT_TRUE(main.document->selection().contains(first));

    main.document->select(second);
    detached.document->reconcile(before);
    EXPECT_EQ(main.document->primary(), 0U);
    main.document->select(first);
    detached.document->reconcile(after);
    EXPECT_EQ(detached.document->primary(), first);
    EXPECT_FALSE(detached.document->selection().contains(second));
}

TEST(EditorDocumentViews, SharedClipSurvivesHiddenPlayersScrubbingAndSimulation) {
    using namespace tajs;
    assets::AnimationSetAsset source;
    source.nodes.push_back({.name = "Box"});
    source.clips.push_back({.name = "Slide",
                            .key = "slide",
                            .duration_seconds = 2,
                            .tracks = {{.property = "translation", .components = 3, .times = {0, 2}, .values = {0, 0, 0, 2, 0, 0}}}});
    assets::AssetDatabase                 database;
    auto const                            animation = database.create("Animation", source);
    scene::SceneDocument                  document;
    scene::AnimationPlayerComponent const authored{.source = animation, .time_seconds = .25F, .playing = true};
    auto const                            root = document.insert({.name = "Player", .components = {.animation_player = authored}});
    auto const                            box = document.insert(
        {.name = "Box",
         .parent = root,
         .components = {.static_mesh = scene::StaticMeshComponent{.mesh = assets::engine_primitive_id(assets::PrimitiveKind::Box)},
                        .animation_node = scene::AnimationNodeComponent{.index = 0}}});
    editor::SceneDocumentViewState first, second(first.document);
    editor::SceneViewport          a, b;
    auto                           frame = renderer::frame_options(scene::RenderSettings{});
    auto                           drain = [](auto& viewport, auto& view) {
        return viewport.request({64, 64}, {.render = true, .pipelines = {}}, viewport.display_camera(view), {}, {});
    };
    auto step = [&](std::uint64_t update) {
        b.tick_preview(document, database, second, update, .25F);
        a.tick_preview(document, database, first, update, .25F);
    };
    a.refresh(document, database, first, frame, {}, {});
    drain(a, first);
    step(1);
    auto& preview = *first.editor_world();
    ASSERT_FALSE(preview.playing());
    ASSERT_EQ(a.world().sections.size(), 1U);
    EXPECT_FLOAT_EQ(a.world().sections.front().transform._41, .25F);
    preview.play(root, true);
    step(2);
    drain(a, first);
    b.refresh(document, database, second, frame, {}, {});
    drain(b, second);
    ASSERT_EQ(b.world().sections.size(), 1U);
    EXPECT_FLOAT_EQ(b.world().sections.front().transform._41, .5F);
    // The selected player owns its animated child. Frame selection and its
    // outline must follow the pose extracted by each view, including when
    // one view still has an older pose queued.
    first.document->select(root);
    scene::EntityTransforms const transforms(document);
    auto const                    selected = transforms.index(first.document->primary()).value();
    a.set_outline({document, transforms, selected});
    b.set_outline({document, transforms, selected});
    auto const center = [](editor::SceneViewport const& viewport) {
        auto const& bounds = viewport.selection_bounds().value();
        return (bounds.min.x + bounds.max.x) * .5F;
    };
    EXPECT_FLOAT_EQ(center(a), .5F);
    step(3);
    EXPECT_FLOAT_EQ(a.world().sections.front().transform._41, .75F);
    EXPECT_FLOAT_EQ(b.world().sections.front().transform._41, .75F);
    EXPECT_FLOAT_EQ(center(a), .75F);
    EXPECT_FLOAT_EQ(center(b), .75F);
    EXPECT_GE(a.cached_pose_updates(), 2U);
    EXPECT_GE(b.cached_pose_updates(), 1U);
    drain(a, first);
    b.set_visibility(document, database, second, {root});
    drain(b, second);
    step(4);
    EXPECT_TRUE(b.world().sections.empty());
    EXPECT_FALSE(b.selection_bounds());
    EXPECT_FLOAT_EQ(a.world().sections.front().transform._41, 1.F);
    drain(a, first);
    b.set_visibility(document, database, second, {box});
    drain(b, second);
    second.editor_world()->seek(root, 1.75F);
    step(5);
    EXPECT_TRUE(b.world().sections.empty());
    EXPECT_FLOAT_EQ(a.world().sections.front().transform._41, 1.75F);
    EXPECT_TRUE(drain(a, first).reset);
    EXPECT_TRUE(drain(b, second).reset);
    b.set_visibility(document, database, second, {});
    drain(b, second);
    ASSERT_EQ(b.world().sections.size(), 1U);
    EXPECT_FLOAT_EQ(b.world().sections.front().transform._41, 1.75F);
    EXPECT_FLOAT_EQ(center(b), 1.75F);
    preview.seek(root, .25F);
    step(6);
    drain(a, first);
    second.editor_world()->seek(root, 1.75F);
    step(7);
    EXPECT_FLOAT_EQ(center(a), 1.75F);
    EXPECT_FLOAT_EQ(center(b), .25F);
    drain(b, second);
    step(8);
    EXPECT_FLOAT_EQ(center(b), 1.75F);
    drain(a, first);
    drain(b, second);
    auto const edit_camera = second.camera;
    b.toggle_simulation(document, database, second, {});
    drain(b, second);
    step(9);
    EXPECT_TRUE(b.simulating());
    EXPECT_TRUE(b.animation_playback().at(0).playing);
    EXPECT_FALSE(preview.playing());
    EXPECT_FLOAT_EQ(a.world().sections.front().transform._41, 1.75F);
    EXPECT_NE(b.world().sections.at(0).transform._41, 1.75F);
    // Even queued Outliner and drag callbacks must leave the live session intact.
    auto const simulated = b.world().sections.at(0).transform._41;
    drain(b, second);
    EXPECT_THROW(b.set_visibility(document, database, second, {root}), std::invalid_argument);
    EXPECT_TRUE(second.hidden.empty());
    b.set_drag_world(&a.world(), 1);
    b.set_drag_world(nullptr, 0);
    EXPECT_FALSE(drain(b, second).world);
    ASSERT_TRUE(b.simulating());
    EXPECT_FLOAT_EQ(b.world().sections.at(0).transform._41, simulated);
    // Navigating the simulation and losing its GPU view must leave the editing camera intact.
    auto fly = edit_camera;
    fly.position.x += 8.F;
    b.set_camera(second, fly);
    EXPECT_FLOAT_EQ(b.display_camera(second).position.x, fly.position.x);
    EXPECT_FLOAT_EQ(b.editing_camera(second).position.x, edit_camera.position.x);
    b.release_graphics();
    b.refresh(document, database, second, frame, {}, {});
    EXPECT_TRUE(b.simulating());
    EXPECT_FLOAT_EQ(b.world().sections.at(0).transform._41, simulated);
    EXPECT_FLOAT_EQ(b.display_camera(second).position.x, fly.position.x);
    a.set_visibility(document, database, first, {root});
    EXPECT_TRUE(a.world().sections.empty());
    a.set_visibility(document, database, first, {});
    drain(a, first);
    a.set_drag_world(&b.world(), 1);
    EXPECT_TRUE(drain(a, first).world);
    a.set_drag_world(nullptr, 0);
    EXPECT_TRUE(drain(a, first).world);
    b.toggle_simulation(document, database, second, {});
    b.refresh(document, database, second, frame, {}, {});
    drain(b, second);
    EXPECT_FLOAT_EQ(b.display_camera(second).position.x, edit_camera.position.x);
    EXPECT_FLOAT_EQ(b.world().sections.at(0).transform._41, 1.75F);
    preview.reset_pose(root, authored);
    step(10);
    EXPECT_FLOAT_EQ(a.world().sections.front().transform._41, .25F);
    EXPECT_FLOAT_EQ(b.world().sections.at(0).transform._41, .25F);
    EXPECT_EQ(document.get<scene::AnimationPlayerComponent>(root), authored);
    EXPECT_FLOAT_EQ(document.get<scene::TransformComponent>(box).position.x, 0.F);
}

TEST(EditorDocumentViews, SharedSkyAndParticlesRespectViewVisibilityAndSubmissionLag) {
    using namespace tajs;
    using namespace std::chrono_literals;
    scene::SceneDocument  document;
    assets::AssetDatabase database;
    auto const            sky = scene::create_entity(document, database, scene::EntityTemplate::Environment, {});
    document.patch<scene::Environment>(sky,
                                       [](auto& value) { value.sky_clock = scene::SkyClock{.hours = 12.F, .minutes_per_second = 60.F}; });
    auto const emitter = scene::create_entity(document, database, scene::EntityTemplate::ParticleEmitter, {});
    document.set(emitter, scene::ParticleEmitterComponent{.rate = 16U, .prewarm = false, .lifetime_s = 1.F});
    editor::SceneDocumentViewState first, second(first.document);
    editor::SceneViewport          a, b;
    auto                           frame = renderer::frame_options(scene::RenderSettings{});
    a.refresh(document, database, first, frame, {}, {});
    b.refresh(document, database, second, frame, {}, {});
    auto drain = [](auto& viewport, auto& view) {
        return viewport.request({64, 64}, {.render = true, .pipelines = {}}, viewport.display_camera(view), {}, {});
    };
    auto const initial = drain(a, first);
    auto const other = drain(b, second);
    EXPECT_NE(initial.target, other.target);
    auto& preview = *first.editor_world();
    ASSERT_TRUE(a.displayed_sky_clock(sky));
    ASSERT_EQ(a.world().sections.size(), 1U);
    preview.play_sky(true);
    preview.play_particles(true);
    auto step = [&](std::uint64_t update) {
        a.tick_preview(document, database, first, update, .25F);
        b.tick_preview(document, database, second, update, .25F);
    };
    step(1);
    EXPECT_FLOAT_EQ(a.displayed_sky_clock(sky)->hours, 12.25F);
    EXPECT_FLOAT_EQ(b.displayed_sky_clock(sky)->hours, 12.25F);
    EXPECT_EQ(preview.particle_time(), 250ms);
    EXPECT_EQ(b.world().sections.size(), 5U);
    drain(a, first);
    step(2);
    EXPECT_FLOAT_EQ(a.displayed_sky_clock(sky)->hours, 12.5F);
    EXPECT_FLOAT_EQ(b.displayed_sky_clock(sky)->hours, 12.25F);
    drain(b, second);
    preview.freeze(true);
    step(3);
    EXPECT_FLOAT_EQ(b.displayed_sky_clock(sky)->hours, 12.5F);
    EXPECT_EQ(preview.particle_time(), 500ms);
    b.set_visibility(document, database, second, {sky, emitter});
    EXPECT_FALSE(b.displayed_sky_clock(sky));
    EXPECT_TRUE(b.world().sections.empty());
    auto camera = second.camera;
    camera.position.x += 3.F;
    b.set_camera(second, camera);
    EXPECT_NE(first.camera.position.x, second.camera.position.x);
    drain(a, first);
    drain(b, second);
    preview.play_particles(false);
    preview.freeze(false);
    step(4);
    EXPECT_FLOAT_EQ(a.displayed_sky_clock(sky)->hours, 12.75F);
    EXPECT_EQ(preview.particle_time(), 500ms);
    b.set_visibility(document, database, second, {});
    ASSERT_TRUE(b.displayed_sky_clock(sky));
    EXPECT_FLOAT_EQ(b.displayed_sky_clock(sky)->hours, 12.75F);
    EXPECT_EQ(b.world().sections.size(), 9U);
    drain(a, first);
    drain(b, second);
    preview.reset(document);
    step(5);
    EXPECT_FALSE(preview.playing());
    EXPECT_EQ(preview.particle_time(), 0ns);
    EXPECT_FLOAT_EQ(a.displayed_sky_clock(sky)->hours, 12.F);
    EXPECT_EQ(b.world().sections.size(), 1U);
    EXPECT_EQ(document.get<scene::Environment>(sky).sky_clock, (scene::SkyClock{.hours = 12.F, .minutes_per_second = 60.F}));
}

TEST(EditorDocumentViews, SettingsRetainUnrelatedPublications) {
    using namespace tajs;
    auto const                     document = scene::create_default_scene();
    assets::AssetDatabase const    assets;
    editor::SceneViewport          viewport;
    editor::SceneDocumentViewState view;
    scene::RenderSettings          settings;
    auto const update = [&] { viewport.update_settings(document, view, renderer::frame_options(settings), settings.camera_clipping()); };
    auto const refresh = [&] { viewport.refresh(document, assets, view, renderer::frame_options(settings), {}, {}); };
    auto const frame = [&] { return viewport.request({64, 64}, {.render = true, .pipelines = {}}, viewport.display_camera(view), {}, {}); };
    refresh();
    auto const first = frame();
    ASSERT_TRUE(first.world);
    settings.exposure_ev = 2;
    settings.ray_traversal = scene::RayTraversalMethod::Wide4;
    update();
    EXPECT_FALSE(viewport.publication_pending());
    auto const display = frame();
    EXPECT_EQ(display.target, first.target);
    EXPECT_FALSE(display.world);
    EXPECT_FALSE(display.reset);
    EXPECT_EQ(display.frame.exposure_ev, 2.F);

    // A view-local filter changes lighting without republishing the World.
    viewport.set_output(document, assets, view, renderer::Output::Lighting, 0,
                        {renderer::NormalFilter::Variance, renderer::HemisphereCorrection::Both, renderer::ReliefMode::Metric});
    update();
    auto const filtered = frame();
    EXPECT_EQ(filtered.target, first.target);
    EXPECT_FALSE(filtered.world);
    EXPECT_EQ(filtered.frame.normal_comparison.filter, renderer::NormalFilter::Variance);
    EXPECT_EQ(filtered.frame.normal_comparison.hemisphere, renderer::HemisphereCorrection::Both);
    EXPECT_EQ(filtered.frame.normal_comparison.relief, renderer::ReliefMode::Metric);
    EXPECT_FALSE(renderer::frame_options(settings).normal_comparison.active());

    // An override can be the first consumer of an edited acceleration layout.
    viewport.set_output(document, assets, view, renderer::Output::PathReference);
    auto const reference = frame();
    ASSERT_TRUE(reference.world);
    ASSERT_NE(reference.target, first.target);
    EXPECT_EQ(reference.target->ray_build.traversal, scene::RayTraversalMethod::Wide4);
    settings.ao_radius = 2.F;
    update();
    EXPECT_FALSE(viewport.publication_pending());
    auto const retained = frame();
    EXPECT_EQ(retained.frame.output, renderer::Output::PathReference);
    EXPECT_FALSE(retained.frame.normal_comparison.active());
    EXPECT_EQ(retained.target, reference.target);
    EXPECT_FALSE(retained.world);

    // Only an authored camera inheriting clipping needs the new project range.
    settings.camera_far_m *= .5F;
    update();
    EXPECT_FALSE(viewport.publication_pending());
    view.preview_camera = document.active_camera;
    refresh();
    ASSERT_EQ(viewport.world().camera.far_distance_m, settings.camera_far_m);
    settings.camera_far_m *= .5F;
    update();
    EXPECT_TRUE(viewport.publication_pending());
    refresh();
    EXPECT_EQ(viewport.world().camera.far_distance_m, settings.camera_far_m);
    viewport.set_output(document, assets, view, renderer::Output::PathReference);
    EXPECT_EQ(viewport.frame().normal_comparison, filtered.frame.normal_comparison);
    settings.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    update();
    EXPECT_TRUE(viewport.publication_pending());
}

TEST(EditorDocumentViews, CompletedViewportCadence) {
    using namespace tajs;
    renderer::CompletedRenderFrame first, next;
    first.status = next.status = diagnostics::Status::Valid;
    first.frame_id = 1;
    next.frame_id = 2;
    first.context.view_id = next.context.view_id = 7;
    first.record_begin_ns = 10000000;
    next.record_begin_ns = 30000000;
    next.measure_cadence(first);
    EXPECT_DOUBLE_EQ(next.viewport_seconds, 0.02);
    ++next.render_settings_identity;
    next.plan.effective.gpu_shadow_culling = !first.plan.effective.gpu_shadow_culling;
    next.measure_cadence(first);
    EXPECT_DOUBLE_EQ(next.viewport_seconds, 0.02);
    next.plan.requested.output = renderer::Output::PathReference;
    next.measure_cadence(first);
    EXPECT_EQ(next.viewport_seconds, 0.);
    next.plan.requested.output = first.plan.requested.output;
    first.status = diagnostics::Status::Canceled;
    next.measure_cadence(first);
    EXPECT_EQ(next.viewport_seconds, 0.);
    first.status = diagnostics::Status::Valid;
    first.context.cadence_epoch++;
    next.measure_cadence(first);
    EXPECT_EQ(next.viewport_seconds, 0.);
    first.context.cadence_epoch--;
    first.context.view_id++;
    next.measure_cadence(first);
    EXPECT_EQ(next.viewport_seconds, 0.);
    editor::DiagnosticsView view;
    view.follow_viewport = true;
    view.render_frames = {std::make_shared<renderer::CompletedRenderFrame>(next), std::make_shared<renderer::CompletedRenderFrame>(first)};
    view.follow_scene(7);
    EXPECT_EQ(view.selected_frame(), view.render_frames.front());
    view.freeze(true);
    view.follow_scene(8);
    EXPECT_EQ(view.selected_frame(), view.render_frames.front());
    view.freeze(false);
    view.follow_scene(8);
    EXPECT_EQ(view.selected_frame(), view.render_frames.back());
}

TEST(EditorDocumentViews, SceneTimingRequiresACompleteMonotonicClock) {
    using namespace tajs;
    renderer::CompletedRenderFrame frame;
    frame.status = frame.gpu.status = diagnostics::Status::Valid;
    frame.gpu.frequency = 1'000;
    frame.gpu.ticks.resize(renderer::stages.size() + 1, 5);
    frame.gpu.ticks.front() = 1;
    frame.timings.milliseconds.front() = 3;
    EXPECT_EQ(frame.scene_gpu_ms(), 4.0);
    frame.gpu.ticks[2] = 3;
    EXPECT_FALSE(frame.scene_gpu_ms());
    frame.gpu.ticks[2] = 5;
    frame.gpu.status = diagnostics::Status::NotRecorded;
    EXPECT_FALSE(frame.scene_gpu_ms());
    frame.gpu.status = diagnostics::Status::Valid;
    frame.gpu.ticks.pop_back();
    EXPECT_FALSE(frame.scene_gpu_ms());
}

TEST(EditorDocumentViews, FrozenGpuHistoryRetainsViewSelectionAfterEviction) {
    using namespace tajs;
    editor::DiagnosticsView view;
    auto                    main = std::make_shared<renderer::CompletedRenderFrame>();
    main->context.view_id = 1;
    auto other = std::make_shared<renderer::CompletedRenderFrame>();
    other->context.view_id = 2;
    view.render_frames = {main, other};
    view.freeze(true);
    auto newest = std::make_shared<renderer::CompletedRenderFrame>(*main);
    view.render_frames = {newest};
    EXPECT_EQ(view.selected_frame(), other);
    view.view_filter = 1;
    view.selected_render.reset();
    EXPECT_EQ(view.selected_frame(), main);
    EXPECT_EQ(view.latest_document_frame(), newest);
    view.freeze(false);
    EXPECT_EQ(view.selected_frame(), newest);
    EXPECT_TRUE(view.frozen_frames.empty());
}

TEST(EditorDocumentViews, OfflineShaderStatistics) {
    using namespace tajs;
    using renderer::Stage;
    test::TestDirectory dir;
    auto const          report = dir.path() / "lighting.json";
    auto const          vertex = dir.path() / "PreviewVertex.dxil";
    std::ofstream(vertex) << "vertex";
    renderer::CompletedRenderFrame frame;
    frame.stage_shaders[static_cast<unsigned>(Stage::Lighting)] = "ShadeResolvedMaterial.dxil";
    auto const material = std::string("ResolveOpaqueMaterial.dxil");
    frame.plan.passes[static_cast<unsigned>(Stage::Lighting)].execute = true;
    document_json::Json stats{{"schema", 2}, {"target", "gfx1010"}};
    frame.stage_shaders[static_cast<unsigned>(Stage::MaterialResolve)] = material;
    std::string const ao = "RayAmbientOcclusion-compressed8.dxil";
    frame.stage_shaders[static_cast<unsigned>(Stage::Occlusion)] = ao;
    std::string const path = "TraceReferenceOpaque-compressed8-no-mesh-proposals.dxil";
    frame.stage_shaders[static_cast<unsigned>(Stage::Reference)] = path;
    frame.plan.passes[static_cast<unsigned>(Stage::Reference)].execute = true;
    for (auto const& variant : {frame.shader_variant(), material, ao, path}) {
        std::ofstream(dir.path() / variant) << variant;
        stats["shaders"][variant] = {{"shader_sha256", platform::diagnostics::file_sha256(dir.path() / variant)},
                                     {"vertex_sha256", variant == path ? std::string{} : platform::diagnostics::file_sha256(vertex)},
                                     {"vgpr", variant == material ? 99 : 128},
                                     {"sgpr", 102},
                                     {"wave", 64},
                                     {"vgpr_wave_ceiling", variant == material ? 5 : 4},
                                     {"scratch_enabled", false},
                                     {"vgpr_spills", 0},
                                     {"sgpr_spills", 0},
                                     {"isa_bytes", 40460},
                                     {"rga_sha256", std::string(64, 'a')}};
    }
    stats["shaders"][ao]["scalar_loads"] = 17;
    stats["shaders"][ao]["vector_loads"] = 105;
    stats["shaders"][ao]["static_instructions"] = 5011;
    stats["shaders"][ao]["scratch_enabled"] = true;
    stats["shaders"][ao]["scratch_bytes"] = 544;
    std::ofstream(report) << stats.dump();
    auto       load = [&] { return editor::load_shader_stats(dir.path(), "RX;vendor=1002;device=731f;subsystem=0", report); };
    auto const cache = load();
    ASSERT_TRUE(cache.unavailable.empty());
    ASSERT_EQ(cache.variants.size(), 4U);
    EXPECT_TRUE(editor::shader_stat_rows(cache, frame, Stage::Occlusion).empty());
    frame.plan.passes[static_cast<unsigned>(Stage::Occlusion)].execute = true;
    auto const ao_rows = editor::shader_stat_rows(cache, frame, Stage::Occlusion);
    ASSERT_EQ(ao_rows.size(), 5U);
    EXPECT_TRUE(ao_rows.back().second.contains(L"17 scalar / 105 vector"));
    EXPECT_TRUE(ao_rows[3].second.contains(L"544 B"));
    auto const lighting = editor::shader_stat_rows(cache, frame, Stage::Lighting);
    ASSERT_EQ(lighting.size(), 4U);
    EXPECT_TRUE(lighting[1].second.contains(L"128 VGPR"));
    EXPECT_TRUE(editor::shader_stat_rows(cache, frame, Stage::MaterialResolve).empty());
    frame.plan.passes[static_cast<unsigned>(Stage::MaterialResolve)].execute = true;
    auto const resolve = editor::shader_stat_rows(cache, frame, Stage::MaterialResolve);
    ASSERT_EQ(resolve.size(), 4U);
    EXPECT_TRUE(resolve[1].second.contains(L"99 VGPR"));
    EXPECT_FALSE(editor::load_shader_stats(dir.path(), "RX;vendor=1002;device=ffff;subsystem=0", report).unavailable.empty());
    std::ofstream(dir.path() / material) << "changed";
    auto const stale = load();
    EXPECT_EQ(editor::shader_stat_rows(stale, frame, Stage::MaterialResolve).size(), 1U);
    EXPECT_EQ(editor::shader_stat_rows(stale, frame, Stage::Lighting), lighting);
    std::ofstream(vertex) << "changed";
    EXPECT_EQ(editor::shader_stat_rows(load(), frame, Stage::Lighting).size(), 1U);
    EXPECT_EQ(editor::shader_stat_rows(load(), frame, Stage::Reference).size(), 4U);
    std::ofstream(dir.path() / path) << "changed";
    EXPECT_EQ(editor::shader_stat_rows(load(), frame, Stage::Reference).size(), 1U);
    std::ofstream(report) << "{";
    EXPECT_FALSE(load().unavailable.empty());
}

TEST(EditorDocumentViews, Contracts) {
    using namespace tajs;
    using editor::HostId;
    using scene::DocumentKey;
    using scene::DocumentKind;
    retained_history_coverage();
    editor::DocumentViews registry;
    DocumentKey const     level{DocumentKind::Scene, assets::new_asset_id()};
    DocumentKey const     material{DocumentKind::Asset, assets::new_asset_id()};
    DocumentKey const     settings{DocumentKind::ProjectSettings, assets::new_asset_id()};
    auto const            level_view = registry.open(level);
    auto const            material_view = registry.open(material);
    auto const            scene_state = registry.find(level)->scene_state;
    auto const            material_state = registry.find(material)->asset_state;
    scene_state->document->select(72);
    scene_state->output = renderer::Output::Normals;
    scene_state->reference_override = true;
    material_state->y = 125.F;

    require(registry.open(material) == material_view && registry.ordered().size() == 2,
            "Opening an existing document must focus the original view.");
    constexpr HostId floating = 9;
    require(registry.move(material_view, floating), "The active document must be attachable to another host.");
    require(registry.active() == level_view && registry.active(floating) == material_view,
            "Rehosting must update both hosts and preserve their independent selection.");

    editor::DiagnosticsView                 diagnostics;
    renderer::RenderDiagnosticContext const main_frame{.view_id = level_view, .host_id = editor::main_document_host};
    renderer::RenderDiagnosticContext const detached_frame{.view_id = material_view, .host_id = floating};
    renderer::RenderDiagnosticContext const thumbnail{.view_id = 0, .host_id = editor::main_document_host};
    require(diagnostics.matches_document_frame(main_frame) && diagnostics.matches_document_frame(detached_frame) &&
                !diagnostics.matches_document_frame(thumbnail),
            "Unfiltered document diagnostics must accept either document and ignore a later thumbnail completion.");
    auto main_completed = std::make_shared<renderer::CompletedRenderFrame>();
    main_completed->context = main_frame;
    auto detached_completed = std::make_shared<renderer::CompletedRenderFrame>();
    detached_completed->context = detached_frame;
    auto thumbnail_completed = std::make_shared<renderer::CompletedRenderFrame>();
    thumbnail_completed->context = thumbnail;
    diagnostics.render_frames = {main_completed, detached_completed, thumbnail_completed};
    require(diagnostics.latest_document_frame() == detached_completed,
            "A later thumbnail must not replace the newest document frame used by menus or capture context.");
    diagnostics.selected_render = main_completed;
    require(diagnostics.latest_document_frame() == detached_completed,
            "A frozen selection must not replace the live document context for a new capture.");
    diagnostics.host_filter = editor::main_document_host;
    require(diagnostics.latest_document_frame() == main_completed,
            "Live capture context must respect the host filter even after a later thumbnail or detached completion.");
    require(diagnostics.matches_document_frame(main_frame) && !diagnostics.matches_document_frame(detached_frame) &&
                !diagnostics.matches_document_frame(thumbnail),
            "Main host zero is a valid filter, but its background thumbnail cannot trigger a document capture.");
    diagnostics.host_filter.reset();
    diagnostics.view_filter = material_view;
    require(!diagnostics.matches_document_frame(main_frame) && diagnostics.matches_document_frame(detached_frame) &&
                !diagnostics.matches_document_frame(thumbnail),
            "A selected detached document must preserve its frame identity independently of other completions.");
    diagnostics.view_filter = 0;
    require(!diagnostics.matches_document_frame(thumbnail),
            "An explicit zero-view filter must not make background thumbnail work a document frame.");
    require(registry.open(material) == material_view && registry.find(material)->host == floating,
            "Opening a floating document must focus it in its current host.");
    require(registry.move(material_view, editor::main_document_host), "A floating document must dock.");
    require(registry.find(material)->asset_state == material_state && registry.find(material)->asset_state->y == 125.F,
            "Docking must preserve the view state itself.");
    require(registry.find(level)->scene_state == scene_state && scene_state->document->primary() == 72 &&
                scene_state->output == renderer::Output::Normals && scene_state->render_output() == renderer::Output::PathReference,
            "Moving another view must preserve the Scene's selection and independent reference override.");
    scene_state->reference_override = false;
    require(scene_state->render_output() == renderer::Output::Normals,
            "Disabling the reference override must reveal the retained ordinary output.");

    auto const settings_view = registry.open(settings);
    auto const settings_state = registry.find(settings)->project_settings_state;
    settings_state->search = L"Shadows";
    settings_state->group = 1U;
    require(registry.move(settings_view, floating) && registry.active() == material_view && registry.active(floating) == settings_view &&
                registry.find(settings)->project_settings_state == settings_state && settings_state->search == L"Shadows" &&
                settings_state->group == 1U,
            "Project Settings must share document hosting and preserve its view state.");
    require(registry.close(settings_view) && registry.active(floating) == 0, "Closing Project Settings must clear its floating host.");
    auto const duplicate = registry.duplicate_scene_view(level_view);
    auto const sibling = registry.find(duplicate)->scene_state;
    ASSERT_TRUE(registry.move(duplicate, floating));
    EXPECT_EQ(sibling->document->primary(), 72U);
    sibling->document->select(40, ui::SelectionChange::Toggle);
    EXPECT_EQ(scene_state->document->primary(), 40U);
    EXPECT_TRUE(scene_state->document->selection().contains(72));
    scene_state->document->select(40, ui::SelectionChange::Toggle);
    EXPECT_EQ(sibling->document->primary(), 72U);
    sibling->hidden.insert(72);
    sibling->reference_override = true;
    EXPECT_TRUE(scene_state->hidden.empty());
    EXPECT_FALSE(scene_state->reference_override);
    sibling->source_edit = editor::SourceEditContext{assets::new_asset_id(), 72};
    sibling->editor_world()->freeze(true);
    EXPECT_FALSE(scene_state->editor_world()->frozen());
    sibling->source_edit.reset();
    scene_state->editor_world()->freeze(true);
    EXPECT_TRUE(sibling->editor_world()->frozen());
    ASSERT_TRUE(registry.close(duplicate));
    EXPECT_EQ(scene_state->document->primary(), 72U);
    require(registry.close(material_view) && registry.close(level_view) && registry.active() == 0 && registry.ordered().empty(),
            "Closing the final view must leave the workspace empty.");
    auto const reopened = registry.open(level, false);
    EXPECT_EQ(registry.find(reopened)->scene_state->document->primary(), 0U);
    EXPECT_FALSE(registry.find(reopened)->scene_state->editor_world()->frozen());
    require(reopened != level_view && registry.active() == 0 && registry.find(reopened)->document == level,
            "Opening a restored draft in the background must not activate it or reuse a closed view ID.");
    registry.clear();
    require(registry.open(material) != material_view, "Changing projects must invalidate stale view commands.");
}
